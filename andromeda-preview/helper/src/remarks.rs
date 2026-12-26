//! What people say to each other on an open PDF: the list of its marks with their words, answers, and what is done.

use crate::decode::{Pdf, letters, sealed};
use crate::edit::{Reader, len, pen, read_body};
use crate::proto::{ERR_BAD_REQUEST, ERR_RANGE, Msg, OP_REMARKS_REPLY};
use crate::select::Letters;
use andromeda_pdf::marks::{self, Kind};
use andromeda_pdf::remarks::{self, Remark};
use rustix::fd::OwnedFd;

/// A name is cut at these many bytes, and what is said, and the words of the page a mark stands on.
const NAME: usize = 256;
const SAID: usize = 1 << 15;
const QUOTE: usize = 400;

fn cut(s: &str, most: usize) -> &str {
    &s[..s.floor_char_boundary(most)]
}

fn put(out: &mut Vec<u8>, text: &str) {
    out.extend_from_slice(&len(text).to_le_bytes());
    out.extend_from_slice(text.as_bytes());
}

/// The words of a page that lines of a mark stand on.
fn quote(page: &Letters, lines: &[[f64; 4]]) -> String {
    let mut out = String::new();
    for (i, c) in page.chars().iter().enumerate() {
        let [x0, y0, x1, y1] = page.area(i);
        let (x, y) = (f64::midpoint(x0, x1), f64::midpoint(y0, y1));
        if !lines.iter().any(|l| x >= l[0] && x <= l[2] && y >= l[1] && y <= l[3]) {
            // Words that do not follow each other are parted.
            if !out.is_empty() && !out.ends_with(' ') {
                out.push(' ');
            }
        } else if !c.is_whitespace() {
            out.push(*c);
        } else if !out.is_empty() && !out.ends_with(' ') {
            out.push(' ');
        }
        if out.len() > QUOTE {
            break;
        }
    }
    out.truncate(out.trim_end().len());
    out
}

impl Pdf {
    /// Every mark that says something or could, in the layout of `OP_REMARKS_REPLY`. `look`: only when one of the first
    /// pages has any, so that a document that is only read is not opened by the engine.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    pub fn remarks(&mut self, look: bool) -> Result<(Msg, Option<OwnedFd>), u32> {
        if look && !self.any_marks() {
            return Ok((Msg::new(OP_REMARKS_REPLY, 0, 0, 0, 0), None));
        }
        let all = remarks::remarks(self.engine()?);
        let mut out = Vec::new();
        let mut words: Option<(u32, Option<Letters>)> = None;
        for r in &all {
            if r.kind.on_words() && words.as_ref().is_none_or(|w| w.0 != r.page) {
                let page = self.page(r.page)?;
                words = Some((r.page, letters(&page, &mut self.old.borrow_mut()).map(|l| l.0)));
            }
            let on = match &words {
                Some((_, Some(page))) if r.kind.on_words() => quote(page, &r.lines),
                _ => String::new(),
            };
            record(&mut out, r, &on);
        }
        let fd = if all.is_empty() { None } else { Some(sealed("preview-remarks", &out)?) };
        Ok((Msg::new(OP_REMARKS_REPLY, 0, u32::try_from(all.len()).unwrap_or(0), 0, 0), fd))
    }

    /// Answers the mark `id` with the body: u32 bytes of a name, the name, the words. The reply's b is the answer's id.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without words, `ERR_RANGE` for an unknown id.
    pub fn answer(&mut self, id: u32, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let author = r.name()?;
        let text = r.text().ok().filter(|t| !t.trim().is_empty()).ok_or(ERR_BAD_REQUEST)?;
        let (page, new) = remarks::reply(self.engine()?, id, &author, text).ok_or(ERR_RANGE)?;
        self.edited(&[page], new)
    }

    /// Says that the mark `id` is done, or not after all, in the name of `author`.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a name that is no text, `ERR_RANGE` for an unknown id.
    pub fn finish(&mut self, id: u32, done: bool, author: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let author = std::str::from_utf8(author).map_err(|_| ERR_BAD_REQUEST)?;
        let page = remarks::finish(self.engine()?, id, cut(author, NAME), done).ok_or(ERR_RANGE)?;
        self.edited(&[page], id)
    }

    /// Takes a line, an arrow, a box or a circle to other ends, 4 f32, and gives it another pen when a fifth follows.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id or another kind of mark, `ERR_BAD_REQUEST` for malformed ends.
    pub fn reshape(&mut self, id: u32, ends: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let mut r = Reader { bytes: ends };
        let to = r.ends()?;
        let wide = if r.bytes.is_empty() { None } else { Some(pen(&mut r)?) };
        let page = marks::reshape(self.engine()?, id, to, wide).ok_or(ERR_RANGE)?;
        self.edited(&[page], id)
    }
}

fn record(out: &mut Vec<u8>, r: &Remark, quote: &str) {
    for v in [r.id, r.page, r.kind as u32, r.rgb, u32::from(r.done)] {
        out.extend_from_slice(&v.to_le_bytes());
    }
    for v in r.area {
        #[allow(clippy::cast_possible_truncation)]
        out.extend_from_slice(&(v as f32).to_le_bytes());
    }
    out.extend_from_slice(&r.time.unwrap_or(i64::MIN).to_le_bytes());
    put(out, cut(&r.author, NAME));
    put(out, cut(&r.text, SAID));
    put(out, quote);
    out.extend_from_slice(&u32::try_from(r.answers.len()).unwrap_or(0).to_le_bytes());
    for a in &r.answers {
        out.extend_from_slice(&a.id.to_le_bytes());
        out.extend_from_slice(&a.time.unwrap_or(i64::MIN).to_le_bytes());
        put(out, cut(&a.author, NAME));
        put(out, cut(&a.text, SAID));
    }
}

/// What a note or a mark on words can be, by the number the window names it with.
pub(crate) fn kind(number: u32) -> Option<Kind> {
    [Kind::Highlight, Kind::Note, Kind::Ink, Kind::Stamp, Kind::Text, Kind::Underline, Kind::Strike, Kind::Arrow, Kind::Line, Kind::Square, Kind::Circle]
        .into_iter()
        .find(|k| *k as u32 == number)
}
