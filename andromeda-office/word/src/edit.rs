//! Changing a Word file. Each change is made twice: in the file's XML, which is what is saved, and in the engine's model,
//! which is what is drawn. The two must say the same; the tests read the saved file again to see that they do.

use crate::source::{Lean, OBJECT, Script, Source};
use wordcraft_doc::props::CharProps;
use wordcraft_doc::{Document, Path, Pos, StoryRef};

/// A document in hand with the file it came from.
pub struct Paper {
    pub doc: Document,
    pub source: Source,
}

fn bytes_to_chars(text: &str, at: usize) -> Option<usize> {
    text.get(..at).map(|t| t.chars().count())
}

fn chars_to_bytes(text: &str, at: usize) -> usize {
    text.char_indices().nth(at).map_or(text.len(), |(i, _)| i)
}

/// What can be typed into a paragraph.
fn clean(text: &str) -> String {
    text.chars().filter(|&c| c != OBJECT && (!c.is_control() || matches!(c, '\t' | '\n' | '\u{c}' | '\u{e}'))).collect()
}

/// The two in the order of the document.
#[must_use]
pub fn ordered<'a>(a: &'a Pos, b: &'a Pos) -> (&'a Pos, &'a Pos) {
    if (&a.path.0, a.off) <= (&b.path.0, b.off) { (a, b) } else { (b, a) }
}

impl Paper {
    /// Reads the document again from the file as it is now.
    pub(crate) fn again(&mut self) -> Option<()> {
        self.doc = wordcraft_docx::read(&self.source.save().ok()?).ok()?;
        self.source.count_again();
        Some(())
    }

    /// The same, with the caret after the same letters as now.
    pub(crate) fn again_at(&mut self, at: Pos) -> Option<Pos> {
        let letters = self.doc.para(StoryRef::Body, &at.path)?.text.get(..at.off)?.chars().filter(|c| *c != OBJECT).count();
        self.again()?;
        let text = &self.doc.para(StoryRef::Body, &at.path)?.text;
        let mut ends = text.char_indices().filter(|(_, c)| *c != OBJECT).map(|(i, c)| i + c.len_utf8());
        let off = if letters == 0 { text.find(|c| c != OBJECT).unwrap_or(0).min(at.off) } else { ends.nth(letters - 1)? };
        Some(Pos { off, ..at })
    }

    /// Puts text in place of what is between two places in one paragraph. Where the caret is then.
    fn put(&mut self, path: &Path, from: usize, to: usize, text: &str) -> Option<Pos> {
        let text = clean(text);
        let para = self.doc.para(StoryRef::Body, path)?;
        let (was, nth) = (para.text.clone(), para.nth);
        let (a, b) = (bytes_to_chars(&was, from)?, bytes_to_chars(&was, to)?);
        let put = self.source.replace(nth, &was, a, b, &text)?;
        let at = chars_to_bytes(&was, put.at);
        let props = match put.lean {
            Lean::Before => para.props_at(at),
            Lean::First => para.props_of_char(from),
            Lean::After => para.props_of_char(to),
            Lean::End => &para.mark,
        };
        let mut props = props.clone();
        (props.del, props.sym_font) = (None, None);
        let kept: Vec<usize> = put.kept.iter().map(|&k| chars_to_bytes(&was, k)).collect();
        let at = if put.lean == Lean::After { from + kept.len() * OBJECT.len_utf8() } else { at };
        let para = self.doc.para_mut(StoryRef::Body, path).ok()?;
        // The engine gives an emptied paragraph the looks of what was in it; the file keeps its own.
        let mark = para.mark.clone();
        para.delete_except(from, to, &kept).ok()?;
        para.mark = mark;
        let mut next = at;
        for (long, script) in put.parts {
            let mut props = props.clone();
            if let Some(script) = script {
                props.cs = (script == Script::Complex).then_some(true);
                props.rtl = (script == Script::Right).then_some(true);
            }
            para.insert_text(next, text.get(next - at..next - at + long)?, &props).ok()?;
            next += long;
        }
        let off = if text.is_empty() { from } else { at + text.len() };
        let at = Pos::new(StoryRef::Body, path.clone(), off);
        if put.sure { Some(at) } else { self.again_at(at) }
    }

    /// Types text, in place of what is between `a` and `b`. Where the caret is then; None: this place can't be changed.
    pub fn write(&mut self, a: &Pos, b: &Pos, text: &str) -> Option<Pos> {
        let (a, b) = ordered(a, b);
        if a.path == b.path {
            return self.put(&a.path, a.off, b.off, text);
        }
        let at = self.delete(a, b)?;
        self.put(&at.path, at.off, at.off, text)
    }

    /// Takes out what is between two places.
    pub fn delete(&mut self, a: &Pos, b: &Pos) -> Option<Pos> {
        let (a, b) = ordered(a, b);
        if a.path == b.path {
            return self.put(&a.path, a.off, b.off, "");
        }
        let paths = self.doc.paths_between(a, b);
        if a.path.parent() != b.path.parent() {
            // Into or out of a table: its cells stay, empty.
            for path in paths.iter().rev() {
                let long = self.doc.para(StoryRef::Body, path)?.text.len();
                let from = if *path == a.path { a.off } else { 0 };
                let to = if *path == b.path { b.off } else { long };
                self.put(path, from, to, "")?;
            }
            return Some(a.clone());
        }
        let long = self.doc.para(StoryRef::Body, &a.path)?.text.len();
        // An empty paragraph gives its place to the one that comes up, and that one keeps its looks.
        let empty = a.off == 0 && long == 0;
        self.put(&b.path, 0, b.off, "")?;
        self.put(&a.path, a.off, long, "")?;
        let (first, second) = (self.doc.para(StoryRef::Body, &a.path)?, self.doc.para(StoryRef::Body, &b.path)?);
        let (one, two) = (first.nth, second.nth);
        let mut plain = first.section.is_none() && second.section.is_none() && b.path.last() == a.path.last() + 1;
        plain &= !self.source.clear_between(one, two)?;
        if !self.source.join(one, two, empty) {
            return None;
        }
        if !plain {
            self.again()?;
            return Some(a.clone());
        }
        let second = self.doc.remove_block(StoryRef::Body, &b.path).ok()?;
        let second = second.as_para()?.clone();
        let first = self.doc.para_mut(StoryRef::Body, &a.path).ok()?;
        let (looks, mark) = if empty { (second.props.clone(), second.mark.clone()) } else { (first.props.clone(), first.mark.clone()) };
        first.append(second);
        (first.props, first.mark) = (looks, mark);
        Some(a.clone())
    }

    /// Ends the paragraph here and begins a new one.
    pub fn split(&mut self, at: &Pos) -> Option<Pos> {
        let para = self.doc.para(StoryRef::Body, &at.path)?;
        let (was, nth) = (para.text.clone(), para.nth);
        let (new, sure, empty) = self.source.split(nth, &was, bytes_to_chars(&was, at.off)?)?;
        let (mark, carried) = (para.mark.clone(), CharProps { sym_font: None, ..para.props_at(at.off).unlinked() });
        let sure = sure && !(empty && was[..at.off].ends_with(OBJECT));
        let next = self.doc.split_paragraph(at).ok()?;
        let tail = self.doc.para_mut(StoryRef::Body, &next.path).ok()?;
        tail.nth = new;
        // An empty one is typed on in as before; else each keeps the end it had.
        tail.mark = if empty { carried } else { mark };
        if sure { Some(next) } else { self.again_at(next) }
    }
}
