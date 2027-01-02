//! A piece of XML as it stands in the file: which element is where, so that a change touches nothing but its own place.

/// The names of Word's markup, whatever prefix the file gives them.
const WORD: [&str; 2] =
    ["http://schemas.openxmlformats.org/wordprocessingml/2006/main", "http://purl.oclc.org/ooxml/wordprocessingml/main"];

/// An element. Its bytes are `start..end`, what is between its tags `inner..close`; an empty one has no room between them.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Element {
    /// `w:` and the name for Word's own; for others the name as written.
    pub name: String,
    pub start: usize,
    pub inner: usize,
    pub close: usize,
    pub end: usize,
    pub parent: Option<usize>,
    pub kids: Vec<usize>,
}

impl Element {
    /// Whether it is written as one tag, `<w:tab/>`.
    #[must_use]
    pub fn single(&self) -> bool {
        self.inner == self.end
    }
}

/// The elements of a piece, each before those inside it.
#[derive(Clone, Debug, Default)]
pub struct Tree {
    pub all: Vec<Element>,
}

/// The prefix of Word's names, from the first tag of a part: `w` in nearly every file.
#[must_use]
pub fn word_prefix(xml: &str) -> Option<String> {
    let mut at = 0;
    while let Some(tag) = next_tag(xml, at) {
        at = tag.end;
        if tag.kind != Kind::Open && tag.kind != Kind::Single {
            continue;
        }
        let found = attributes(&xml[tag.start..tag.end]).find(|(_, v)| WORD.contains(v))?;
        return match found.0.split_once(':') {
            Some(("xmlns", prefix)) => Some(prefix.to_owned()),
            _ if found.0 == "xmlns" => Some(String::new()),
            _ => None,
        };
    }
    None
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Kind {
    Open,
    Close,
    Single,
    /// A comment, a declaration, CDATA.
    Other,
}

struct Tag<'a> {
    kind: Kind,
    name: &'a str,
    start: usize,
    end: usize,
}

/// The next tag from `from` on. None at the end, and where the piece is no longer XML.
fn next_tag(xml: &str, from: usize) -> Option<Tag<'_>> {
    let bytes = xml.as_bytes();
    let start = from + xml.get(from..)?.find('<')?;
    let rest = &xml[start..];
    for (opening, closing) in [("<!--", "-->"), ("<![CDATA[", "]]>"), ("<?", "?>"), ("<!", ">")] {
        if rest.starts_with(opening) {
            let end = start + opening.len() + rest[opening.len()..].find(closing)? + closing.len();
            return Some(Tag { kind: Kind::Other, name: "", start, end });
        }
    }
    let mut quote = 0;
    let mut end = start + 1;
    loop {
        match *bytes.get(end)? {
            b'>' if quote == 0 => break,
            c @ (b'"' | b'\'') if quote == 0 => quote = c,
            c if c == quote => quote = 0,
            _ => {}
        }
        end += 1;
    }
    let inside = &xml[start + 1..end];
    let (kind, inside) = if let Some(name) = inside.strip_prefix('/') {
        (Kind::Close, name)
    } else if let Some(name) = inside.strip_suffix('/') {
        (Kind::Single, name)
    } else {
        (Kind::Open, inside)
    };
    let name = inside.split(|c: char| c.is_ascii_whitespace()).next().unwrap_or_default();
    Some(Tag { kind, name, start, end: end + 1 })
}

/// The attributes of a tag as written, entities and all.
pub fn attributes(tag: &str) -> impl Iterator<Item = (&str, &str)> {
    let mut rest = tag.find(|c: char| c.is_ascii_whitespace()).map_or("", |i| &tag[i..]);
    std::iter::from_fn(move || {
        let (name, after) = rest.split_once('=')?;
        let after = after.trim_start();
        let quote = after.chars().next().filter(|c| matches!(c, '"' | '\''))?;
        let (value, next) = after[1..].split_once(quote)?;
        rest = next;
        Some((name.trim(), value))
    })
}

fn canonical(name: &str, prefix: &str) -> String {
    match name.split_once(':') {
        Some((p, local)) if p == prefix => format!("w:{local}"),
        None if prefix.is_empty() => format!("w:{name}"),
        _ => name.to_owned(),
    }
}

/// Where each paragraph of a part is, in the order of the file, one inside another included.
#[must_use]
pub fn paragraphs(xml: &str, prefix: &str) -> Vec<std::ops::Range<usize>> {
    let name = if prefix.is_empty() { "p".to_owned() } else { format!("{prefix}:p") };
    let (mut out, mut open, mut at) = (Vec::new(), Vec::new(), 0);
    while let Some(tag) = next_tag(xml, at) {
        at = tag.end;
        if tag.name != name {
            continue;
        }
        match tag.kind {
            Kind::Open => {
                open.push(out.len());
                out.push(tag.start..tag.end);
            }
            Kind::Single => out.push(tag.start..tag.end),
            Kind::Close => {
                if let Some(i) = open.pop() {
                    out[i].end = tag.end;
                }
            }
            Kind::Other => {}
        }
    }
    out
}

impl Tree {
    /// Reads a piece that begins with an element. None when it is not whole.
    #[must_use]
    pub fn read(xml: &str, prefix: &str) -> Option<Self> {
        let mut all: Vec<Element> = Vec::new();
        let (mut open, mut at): (Vec<usize>, usize) = (Vec::new(), 0);
        while let Some(tag) = next_tag(xml, at) {
            at = tag.end;
            match tag.kind {
                Kind::Open | Kind::Single => {
                    let index = all.len();
                    let parent = open.last().copied();
                    if let Some(parent) = parent {
                        all[parent].kids.push(index);
                    }
                    all.push(Element {
                        name: canonical(tag.name, prefix),
                        start: tag.start,
                        inner: tag.end,
                        close: tag.end,
                        end: tag.end,
                        parent,
                        kids: Vec::new(),
                    });
                    if tag.kind == Kind::Open {
                        open.push(index);
                    }
                }
                Kind::Close => {
                    let element = &mut all[open.pop()?];
                    (element.close, element.end) = (tag.start, tag.end);
                }
                Kind::Other => {}
            }
        }
        (open.is_empty() && !all.is_empty()).then_some(Self { all })
    }

    /// The first child of `of` with this name.
    #[must_use]
    pub fn child(&self, of: usize, name: &str) -> Option<usize> {
        self.all[of].kids.iter().copied().find(|&k| self.all[k].name == name)
    }

    /// `of` and what holds it, from the inside out.
    pub fn up(&self, of: usize) -> impl Iterator<Item = usize> {
        std::iter::successors(Some(of), |&at| self.all[at].parent)
    }
}

const MARKS: [&str; 6] = ["w:bookmarkStart", "w:bookmarkEnd", "w:commentRangeStart", "w:commentRangeEnd", "w:permStart", "w:permEnd"];

/// The tags of a piece that have no partner in it, and the marks that stand alone like the end of a bookmark, in order.
#[must_use]
pub fn unpaired(xml: &str, prefix: &str) -> String {
    let mut left: Vec<(Kind, std::ops::Range<usize>)> = Vec::new();
    let mut at = 0;
    while let Some(tag) = next_tag(xml, at) {
        at = tag.end;
        match tag.kind {
            Kind::Open => left.push((Kind::Open, tag.start..tag.end)),
            Kind::Close => match left.iter().rposition(|(k, _)| *k != Kind::Single).filter(|&i| left[i].0 == Kind::Open) {
                Some(open) => drop(left.remove(open)),
                None => left.push((Kind::Close, tag.start..tag.end)),
            },
            Kind::Single if MARKS.contains(&canonical(tag.name, prefix).as_str()) => left.push((Kind::Single, tag.start..tag.end)),
            Kind::Single | Kind::Other => {}
        }
    }
    left.into_iter().map(|(_, r)| &xml[r]).collect()
}

/// Text for between two tags, or for an attribute.
#[must_use]
pub fn escaped(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\u{20}'..='\u{d7ff}' | '\u{e000}'..='\u{fffd}' | '\u{10000}'.. => out.push(c),
            _ => {}
        }
    }
    out
}

/// The characters of the text in `range`, each with the bytes it is written in.
#[must_use]
pub fn characters(xml: &str, range: std::ops::Range<usize>) -> Vec<(char, std::ops::Range<usize>)> {
    let mut out = Vec::new();
    let mut at = range.start;
    while at < range.end {
        let rest = &xml[at..range.end];
        let Some(first) = rest.chars().next() else { break };
        let (c, long) = match first {
            '&' => match rest.find(';').filter(|&i| i < 12) {
                Some(end) => (entity(&rest[1..end]), end + 1),
                None => (Some('&'), 1),
            },
            '<' => {
                // A comment or CDATA within text.
                let Some(tag) = next_tag(xml, at) else { break };
                if let Some(body) = xml[tag.start..tag.end].strip_prefix("<![CDATA[") {
                    let from = tag.start + 9;
                    for (i, c) in body.trim_end_matches("]]>").char_indices() {
                        out.push((c, from + i..from + i + c.len_utf8()));
                    }
                }
                at = tag.end;
                continue;
            }
            c => (Some(c), c.len_utf8()),
        };
        if let Some(c) = c {
            out.push((c, at..at + long));
        }
        at += long;
    }
    out
}

fn entity(name: &str) -> Option<char> {
    match name {
        "amp" => Some('&'),
        "lt" => Some('<'),
        "gt" => Some('>'),
        "quot" => Some('"'),
        "apos" => Some('\''),
        _ => {
            let code = name.strip_prefix('#')?;
            let code = match code.strip_prefix(['x', 'X']) {
                Some(hex) => u32::from_str_radix(hex, 16).ok()?,
                None => code.parse().ok()?,
            };
            char::from_u32(code)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const PART: &str = "<?xml version=\"1.0\"?><x:document xmlns:x=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><!-- <x:p> -->\
        <x:body><x:p a='>'><x:r><x:t>a &amp; b</x:t><x:tab/></x:r><o:box><x:p/></o:box></x:p><x:p/></x:body></x:document>";

    #[test]
    fn a_paragraph_is_where_it_begins_and_ends() {
        assert_eq!(word_prefix(PART).as_deref(), Some("x"));
        let found: Vec<&str> = paragraphs(PART, "x").into_iter().map(|r| &PART[r]).collect();
        assert_eq!(found.len(), 3);
        assert!(found[0].starts_with("<x:p a='>'>") && found[0].ends_with("</o:box></x:p>"));
        assert_eq!(found[1..], ["<x:p/>", "<x:p/>"]);
    }

    #[test]
    fn a_piece_reads_as_a_tree() {
        let piece = &PART[paragraphs(PART, "x")[0].clone()];
        let tree = Tree::read(piece, "x").unwrap();
        let run = tree.child(0, "w:r").unwrap();
        let text = &tree.all[tree.child(run, "w:t").unwrap()];
        assert_eq!(&piece[text.inner..text.close], "a &amp; b");
        let characters = characters(piece, text.inner..text.close);
        assert_eq!(characters.iter().map(|(c, _)| *c).collect::<String>(), "a & b");
        assert_eq!(&piece[characters[2].1.clone()], "&amp;");
        assert!(tree.all[tree.child(run, "w:tab").unwrap()].single());
        assert!(Tree::read("<x:p><x:r></x:p>", "x").is_none() || Tree::read("<x:p><x:r>", "x").is_none());
    }

    #[test]
    fn attributes_come_as_written() {
        assert_eq!(attributes("<a b=\"1 &lt; 2\" c:d = 'x=\"y\"'/>").collect::<Vec<_>>(), [("b", "1 &lt; 2"), ("c:d", "x=\"y\"")]);
    }
}
