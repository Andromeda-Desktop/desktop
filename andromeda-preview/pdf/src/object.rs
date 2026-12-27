//! PDF objects as values, their text form, and the parser that reads it. The same parser reads page contents
//! ([`Parser::token`]).

use std::fmt::Write as _;
use std::sync::Arc;

/// An object's number and generation.
pub type Id = (u32, u16);

#[derive(Clone, Debug, Default, PartialEq)]
pub enum Obj {
    #[default]
    Null,
    Bool(bool),
    Int(i64),
    Real(f64),
    Str(Vec<u8>),
    Name(Vec<u8>),
    Array(Vec<Self>),
    Dict(Dict),
    Ref(Id),
    Stream(Stream),
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Stream {
    pub dict: Dict,
    /// Its bytes as the dictionary's filters coded them; `None`: those the file has under the object's own number.
    pub data: Option<Arc<Vec<u8>>>,
}

/// A dictionary keeps the order of its keys; the ones in a PDF are small.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Dict(pub Vec<(Vec<u8>, Obj)>);

impl Dict {
    #[must_use]
    pub const fn new() -> Self {
        Self(Vec::new())
    }

    #[must_use]
    pub fn get(&self, key: &str) -> Option<&Obj> {
        self.0.iter().find(|(k, _)| k == key.as_bytes()).map(|(_, v)| v)
    }

    pub fn get_mut(&mut self, key: &str) -> Option<&mut Obj> {
        self.0.iter_mut().find(|(k, _)| k == key.as_bytes()).map(|(_, v)| v)
    }

    #[must_use]
    pub fn has(&self, key: &str) -> bool {
        self.get(key).is_some()
    }

    pub fn set(&mut self, key: &str, value: impl Into<Obj>) {
        let value = value.into();
        match self.get_mut(key) {
            Some(old) => *old = value,
            None => self.0.push((key.as_bytes().to_vec(), value)),
        }
    }

    /// `set`, for a chain that makes a dictionary.
    #[must_use]
    pub fn with(mut self, key: &str, value: impl Into<Obj>) -> Self {
        self.set(key, value);
        self
    }

    pub fn remove(&mut self, key: &str) -> Option<Obj> {
        let at = self.0.iter().position(|(k, _)| k == key.as_bytes())?;
        Some(self.0.remove(at).1)
    }

    #[must_use]
    pub fn is(&self, key: &str, name: &str) -> bool {
        self.get(key).and_then(Obj::name) == Some(name.as_bytes())
    }
}

impl From<Dict> for Obj {
    fn from(v: Dict) -> Self {
        Self::Dict(v)
    }
}
impl From<Id> for Obj {
    fn from(v: Id) -> Self {
        Self::Ref(v)
    }
}
impl From<i64> for Obj {
    fn from(v: i64) -> Self {
        Self::Int(v)
    }
}
impl From<i32> for Obj {
    fn from(v: i32) -> Self {
        Self::Int(i64::from(v))
    }
}
impl From<u32> for Obj {
    fn from(v: u32) -> Self {
        Self::Int(i64::from(v))
    }
}
impl From<f64> for Obj {
    fn from(v: f64) -> Self {
        Self::Real(v)
    }
}
impl From<bool> for Obj {
    fn from(v: bool) -> Self {
        Self::Bool(v)
    }
}
/// A string literal is a name: the most common value by far. Text goes through [`Obj::text`].
impl From<&str> for Obj {
    fn from(v: &str) -> Self {
        Self::Name(v.as_bytes().to_vec())
    }
}
impl From<Vec<Self>> for Obj {
    fn from(v: Vec<Self>) -> Self {
        Self::Array(v)
    }
}
impl From<Stream> for Obj {
    fn from(v: Stream) -> Self {
        Self::Stream(v)
    }
}

/// An array of numbers.
#[must_use]
pub fn numbers(values: &[f64]) -> Obj {
    Obj::Array(values.iter().map(|&v| Obj::Real(v)).collect())
}

impl Obj {
    /// A text string: ASCII as it is, anything else in UTF-16.
    #[must_use]
    pub fn text(text: &str) -> Self {
        if text.bytes().all(|b| (0x20..0x7f).contains(&b) || matches!(b, b'\n' | b'\r' | b'\t')) {
            return Self::Str(text.as_bytes().to_vec());
        }
        let mut out = vec![0xfe, 0xff];
        out.extend(text.encode_utf16().flat_map(u16::to_be_bytes));
        Self::Str(out)
    }

    #[must_use]
    pub fn name(&self) -> Option<&[u8]> {
        if let Self::Name(v) = self { Some(v) } else { None }
    }

    #[must_use]
    pub fn int(&self) -> Option<i64> {
        match self {
            Self::Int(v) => Some(*v),
            #[allow(clippy::cast_possible_truncation)]
            Self::Real(v) if v.is_finite() => Some(*v as i64),
            _ => None,
        }
    }

    #[must_use]
    pub fn number(&self) -> Option<f64> {
        match self {
            #[allow(clippy::cast_precision_loss)]
            Self::Int(v) => Some(*v as f64),
            Self::Real(v) => Some(*v),
            _ => None,
        }
    }

    #[must_use]
    pub fn string(&self) -> Option<&[u8]> {
        if let Self::Str(v) = self { Some(v) } else { None }
    }

    #[must_use]
    pub fn array(&self) -> Option<&[Self]> {
        if let Self::Array(v) = self { Some(v) } else { None }
    }

    /// The dictionary, a stream's too.
    #[must_use]
    pub fn dict(&self) -> Option<&Dict> {
        match self {
            Self::Dict(v) => Some(v),
            Self::Stream(s) => Some(&s.dict),
            _ => None,
        }
    }

    pub fn dict_mut(&mut self) -> Option<&mut Dict> {
        match self {
            Self::Dict(v) => Some(v),
            Self::Stream(s) => Some(&mut s.dict),
            _ => None,
        }
    }

    #[must_use]
    pub fn id(&self) -> Option<Id> {
        if let Self::Ref(id) = self { Some(*id) } else { None }
    }

    #[must_use]
    pub fn is_null(&self) -> bool {
        matches!(self, Self::Null)
    }

    /// Every reference in it, streams' dictionaries included.
    pub fn each_ref(&mut self, f: &mut impl FnMut(&mut Id)) {
        match self {
            Self::Ref(id) => f(id),
            Self::Array(items) => items.iter_mut().for_each(|v| v.each_ref(f)),
            Self::Dict(d) => d.0.iter_mut().for_each(|(_, v)| v.each_ref(f)),
            Self::Stream(s) => s.dict.0.iter_mut().for_each(|(_, v)| v.each_ref(f)),
            _ => {}
        }
    }

    /// Its text form; a stream writes as its dictionary, the bytes are the writer's.
    pub fn write(&self, out: &mut Vec<u8>) {
        match self {
            Self::Null => out.extend_from_slice(b"null"),
            Self::Bool(v) => out.extend_from_slice(if *v { b"true" } else { b"false" }),
            Self::Int(v) => out.extend_from_slice(v.to_string().as_bytes()),
            Self::Real(v) => write_real(*v, out),
            Self::Str(v) => write_string(v, out),
            Self::Name(v) => write_name(v, out),
            Self::Ref((n, g)) => out.extend_from_slice(format!("{n} {g} R").as_bytes()),
            Self::Array(items) => {
                out.push(b'[');
                for (i, v) in items.iter().enumerate() {
                    if i > 0 {
                        out.push(b' ');
                    }
                    v.write(out);
                }
                out.push(b']');
            }
            Self::Dict(d) => write_dict(d, out),
            Self::Stream(s) => write_dict(&s.dict, out),
        }
    }
}

fn write_dict(d: &Dict, out: &mut Vec<u8>) {
    out.extend_from_slice(b"<<");
    for (k, v) in &d.0 {
        write_name(k, out);
        out.push(b' ');
        v.write(out);
    }
    out.extend_from_slice(b">>");
}

/// At most five decimals: a hundredth of a thousandth of a point.
pub fn write_real(v: f64, out: &mut Vec<u8>) {
    let v = if v.is_finite() { v } else { 0.0 };
    let mut text = String::new();
    let _ = write!(text, "{v:.5}");
    let short = text.trim_end_matches('0').trim_end_matches('.');
    out.extend_from_slice(if short.is_empty() || short == "-0" { b"0" } else { short.as_bytes() });
}

fn write_string(v: &[u8], out: &mut Vec<u8>) {
    if v.iter().filter(|b| !(0x20..0x7f).contains(*b)).count() * 4 > v.len() {
        out.push(b'<');
        for b in v {
            out.extend_from_slice(format!("{b:02x}").as_bytes());
        }
        out.push(b'>');
        return;
    }
    out.push(b'(');
    for &b in v {
        match b {
            b'(' | b')' | b'\\' => out.extend_from_slice(&[b'\\', b]),
            0x20..0x7f => out.push(b),
            _ => out.extend_from_slice(format!("\\{b:03o}").as_bytes()),
        }
    }
    out.push(b')');
}

fn write_name(v: &[u8], out: &mut Vec<u8>) {
    out.push(b'/');
    for &b in v {
        if regular(b) && (0x21..0x7f).contains(&b) && b != b'#' {
            out.push(b);
        } else {
            out.extend_from_slice(format!("#{b:02x}").as_bytes());
        }
    }
}

const fn space(b: u8) -> bool {
    matches!(b, 0 | b'\t' | b'\n' | 0x0c | b'\r' | b' ')
}

const fn regular(b: u8) -> bool {
    !space(b) && !matches!(b, b'(' | b')' | b'<' | b'>' | b'[' | b']' | b'{' | b'}' | b'/' | b'%')
}

/// What page contents hold: values, and the operators that use the values before them.
#[derive(Clone, Debug, PartialEq)]
pub enum Token {
    Value(Obj),
    Op(Vec<u8>),
}

/// Reads objects from their text form.
pub struct Parser<'a> {
    data: &'a [u8],
    at: usize,
}

/// Arrays and dictionaries in each other past this depth are cut.
const MAX_DEPTH: usize = 128;

impl<'a> Parser<'a> {
    #[must_use]
    pub const fn new(data: &'a [u8]) -> Self {
        Self { data, at: 0 }
    }

    #[must_use]
    pub const fn at(&self) -> usize {
        self.at
    }

    pub const fn seek(&mut self, at: usize) {
        self.at = at;
    }

    fn peek(&self) -> Option<u8> {
        self.data.get(self.at).copied()
    }

    fn skip_space(&mut self) {
        while let Some(b) = self.peek() {
            if b == b'%' {
                while self.peek().is_some_and(|b| b != b'\n' && b != b'\r') {
                    self.at += 1;
                }
            } else if space(b) {
                self.at += 1;
            } else {
                break;
            }
        }
    }

    /// The next object; `None` at the end or at something else.
    pub fn object(&mut self) -> Option<Obj> {
        match self.value(0, true)? {
            Token::Value(v) => Some(v),
            Token::Op(_) => None,
        }
    }

    /// The next value or operator of page contents, which hold no references.
    pub fn token(&mut self) -> Option<Token> {
        self.value(0, false)
    }

    fn value(&mut self, depth: usize, refs: bool) -> Option<Token> {
        self.skip_space();
        let b = self.peek()?;
        let value = match b {
            b'/' => Obj::Name(self.name()),
            b'(' => Obj::Str(self.literal()),
            b'<' if self.data.get(self.at + 1) == Some(&b'<') => {
                self.at += 2;
                Obj::Dict(self.dict(depth, refs))
            }
            b'<' => Obj::Str(self.hex()),
            b'[' => {
                self.at += 1;
                let mut items = Vec::new();
                loop {
                    self.skip_space();
                    match self.peek() {
                        None => break,
                        Some(b']') => {
                            self.at += 1;
                            break;
                        }
                        _ if depth >= MAX_DEPTH => return None,
                        _ => match self.value(depth + 1, refs)? {
                            Token::Value(v) => items.push(v),
                            Token::Op(_) => {}
                        },
                    }
                }
                Obj::Array(items)
            }
            b'+' | b'-' | b'.' | b'0'..=b'9' => self.number(refs),
            b')' | b'>' | b']' | b'{' | b'}' => {
                self.at += 1;
                return Some(Token::Op(vec![b]));
            }
            _ => {
                let from = self.at;
                while self.peek().is_some_and(regular) {
                    self.at += 1;
                }
                match &self.data[from..self.at] {
                    b"true" => Obj::Bool(true),
                    b"false" => Obj::Bool(false),
                    b"null" => Obj::Null,
                    word => return Some(Token::Op(word.to_vec())),
                }
            }
        };
        Some(Token::Value(value))
    }

    fn dict(&mut self, depth: usize, refs: bool) -> Dict {
        let mut out = Dict::new();
        loop {
            self.skip_space();
            match self.peek() {
                Some(b'/') if depth < MAX_DEPTH => {
                    let key = self.name();
                    match self.value(depth + 1, refs) {
                        Some(Token::Value(v)) => out.0.push((key, v)),
                        _ => return out,
                    }
                }
                Some(b'>') => {
                    self.at = (self.at + 2).min(self.data.len());
                    return out;
                }
                None => return out,
                _ => self.at += 1,
            }
        }
    }

    fn name(&mut self) -> Vec<u8> {
        self.at += 1;
        let mut out = Vec::new();
        while let Some(b) = self.peek().filter(|&b| regular(b)) {
            self.at += 1;
            let hex = |at: usize| self.data.get(at).and_then(|b| char::from(*b).to_digit(16));
            if b == b'#'
                && let (Some(hi), Some(lo)) = (hex(self.at), hex(self.at + 1))
            {
                out.push(u8::try_from(hi * 16 + lo).unwrap_or(b'#'));
                self.at += 2;
            } else {
                out.push(b);
            }
        }
        out
    }

    fn literal(&mut self) -> Vec<u8> {
        self.at += 1;
        let mut out = Vec::new();
        let mut open = 1;
        while let Some(b) = self.peek() {
            self.at += 1;
            match b {
                b'(' => open += 1,
                b')' => {
                    open -= 1;
                    if open == 0 {
                        break;
                    }
                }
                b'\r' => {
                    if self.peek() == Some(b'\n') {
                        self.at += 1;
                    }
                    out.push(b'\n');
                    continue;
                }
                b'\\' => {
                    let Some(e) = self.peek() else { break };
                    self.at += 1;
                    match e {
                        b'n' => out.push(b'\n'),
                        b'r' => out.push(b'\r'),
                        b't' => out.push(b'\t'),
                        b'b' => out.push(8),
                        b'f' => out.push(12),
                        b'\n' => {}
                        b'\r' => {
                            if self.peek() == Some(b'\n') {
                                self.at += 1;
                            }
                        }
                        b'0'..=b'7' => {
                            let mut v = u32::from(e - b'0');
                            for _ in 0..2 {
                                let Some(d) = self.peek().filter(|d| (b'0'..=b'7').contains(d)) else { break };
                                v = v * 8 + u32::from(d - b'0');
                                self.at += 1;
                            }
                            out.push((v & 0xff) as u8);
                        }
                        _ => out.push(e),
                    }
                    continue;
                }
                _ => {}
            }
            out.push(b);
        }
        out
    }

    fn hex(&mut self) -> Vec<u8> {
        self.at += 1;
        let mut out = Vec::new();
        let mut half = None;
        while let Some(b) = self.peek() {
            self.at += 1;
            if b == b'>' {
                break;
            }
            let Some(d) = char::from(b).to_digit(16).and_then(|d| u8::try_from(d).ok()) else { continue };
            match half.take() {
                Some(hi) => out.push(hi << 4 | d),
                None => half = Some(d),
            }
        }
        if let Some(hi) = half {
            out.push(hi << 4);
        }
        out
    }

    fn number(&mut self, refs: bool) -> Obj {
        let from = self.at;
        let mut real = false;
        while let Some(b) = self.peek() {
            match b {
                b'.' => real = true,
                b'+' | b'-' | b'0'..=b'9' => {}
                _ => break,
            }
            self.at += 1;
        }
        let text = std::str::from_utf8(&self.data[from..self.at]).unwrap_or("0");
        if real || text.parse::<i64>().is_err() {
            return Obj::Real(loose_real(text));
        }
        let value = text.parse::<i64>().unwrap_or(0);
        if refs
            && let Ok(number) = u32::try_from(value)
            && let Some(id) = self.reference(number)
        {
            return Obj::Ref(id);
        }
        Obj::Int(value)
    }

    /// "5 0 R" after its first number.
    fn reference(&mut self, number: u32) -> Option<Id> {
        let back = self.at;
        self.skip_space();
        let from = self.at;
        while self.peek().is_some_and(|b| b.is_ascii_digit()) {
            self.at += 1;
        }
        let generation = std::str::from_utf8(&self.data[from..self.at]).ok().and_then(|t| t.parse::<u16>().ok());
        self.skip_space();
        if let Some(generation) = generation
            && self.peek() == Some(b'R')
            && !self.data.get(self.at + 1).copied().is_some_and(regular)
        {
            self.at += 1;
            return Some((number, generation));
        }
        self.at = back;
        None
    }
}

/// Numbers as other programs write them: "--5", "1.2.3" and "12-3" have a value in every reader.
fn loose_real(text: &str) -> f64 {
    if let Ok(v) = text.parse::<f64>() {
        return v;
    }
    let negative = text.starts_with('-');
    let digits = text.trim_start_matches(['+', '-']);
    let mut seen = false;
    let end = digits
        .find(|c: char| if c == '.' { std::mem::replace(&mut seen, true) } else { !c.is_ascii_digit() })
        .unwrap_or(digits.len());
    let v = digits[..end].parse::<f64>().unwrap_or(0.0);
    if negative { -v } else { v }
}

/// The text of a PDF text string: UTF-16, UTF-8 with its mark, or PDFDocEncoding.
#[must_use]
pub fn decode_text(bytes: &[u8]) -> String {
    match bytes {
        [0xfe, 0xff, rest @ ..] => utf16(rest, u16::from_be_bytes),
        [0xff, 0xfe, rest @ ..] => utf16(rest, u16::from_le_bytes),
        [0xef, 0xbb, 0xbf, rest @ ..] => String::from_utf8_lossy(rest).into_owned(),
        _ => bytes.iter().map(|&b| crate::encoding::pdf_doc(b)).collect(),
    }
}

fn utf16(bytes: &[u8], word: fn([u8; 2]) -> u16) -> String {
    let words: Vec<u16> = bytes.chunks_exact(2).map(|c| word([c[0], c[1]])).collect();
    let text = String::from_utf16_lossy(&words);
    // A language mark: ESC, the code, ESC.
    if !text.contains('\u{1b}') {
        return text;
    }
    text.split('\u{1b}').step_by(2).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn round(text: &str) -> String {
        let mut out = Vec::new();
        Parser::new(text.as_bytes()).object().unwrap().write(&mut out);
        String::from_utf8(out).unwrap()
    }

    #[test]
    fn objects_survive_a_round_trip() {
        for text in [
            "<</Type /Page/Kids [1 0 R 22 3 R 5 6]/A (a\\(b\\)\\\\)/N /A#20B/R 1.5/T true/Z null>>",
            "[-3 0.25 <00ff80fe> (x)]",
        ] {
            assert_eq!(round(text), text);
        }
        assert_eq!(round("[1. .5 -0.0 4.000001]"), "[1 0.5 0 4]");
        assert_eq!(round("(a\\\nb\\101\\n)"), "(abA\\012)");
        assert_eq!(round("<</A[1 0 R]%note\n/B<4>>>"), "<</A [1 0 R]/B (@)>>");
    }

    #[test]
    fn page_contents_are_values_and_operators() {
        let mut p = Parser::new(b"/F1 12 Tf [(A) -20 (B)] TJ 1 0 0 RG T*");
        let mut ops = Vec::new();
        while let Some(t) = p.token() {
            if let Token::Op(op) = t {
                ops.push(String::from_utf8(op).unwrap());
            }
        }
        assert_eq!(ops, ["Tf", "TJ", "RG", "T*"]);
    }

    #[test]
    fn deep_or_cut_files_end() {
        assert!(Parser::new(&b"[".repeat(5000)).object().is_none());
        assert!(Parser::new(b"<</A [1 2 (never closed").object().is_some());
    }

    #[test]
    fn text_strings() {
        assert_eq!(decode_text(b"\xfe\xff\x09\x28\x00A"), "नA");
        assert_eq!(decode_text(b"caf\xe9 \x80"), "café •");
        assert_eq!(decode_text(b"\xfe\xff\0\x1b\0e\0n\0\x1b\0H\0i"), "Hi");
        for text in ["plain", "नेपाल", "é"] {
            assert_eq!(decode_text(Obj::text(text).string().unwrap()), text);
        }
    }
}
