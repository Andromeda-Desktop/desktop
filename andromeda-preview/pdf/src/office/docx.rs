//! Writes pages as a Word file: running text in real paragraphs, columns, lists and tables, with the pictures between
//! them, so that it can be written on.

use crate::Error;
use crate::doc::Doc;
use crate::edit::layout::Align;
use crate::office::fit::{self, Fit};
use crate::office::heads::{COUNT, NUMBER};
use crate::office::lists::Lists;
use crate::office::page::{Area, Band, Edge, Look, Mark, Para, Piece, Run, Sheet, complex};
use crate::office::picture::Pictures;
use crate::office::table::{Table, Turn};
use crate::office::xml::{emu, push, told, twips};
use crate::office::zip::Zip;
use crate::office::{Painter, Read, script, shape};
use crate::signs;
use std::collections::{BTreeSet, HashMap};
use std::fmt::Write as _;

/// How high the lines of a font are by themselves, and how much of that is below the baseline, in ems.
fn natural(family: &str) -> (f64, f64) {
    match family {
        "Arial" | "Times New Roman" => (1.149, 0.214),
        "Arial Narrow" => (1.147, 0.212),
        "Courier New" => (1.133, 0.300),
        "Calibri" | "Calibri Light" => (1.221, 0.250),
        "Cambria" => (1.172, 0.222),
        "Verdana" | "Tahoma" => (1.215, 0.210),
        "Georgia" => (1.136, 0.219),
        "Segoe UI" => (1.330, 0.251),
        _ => (1.17, 0.22),
    }
}

const SPACES: &str = "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" \
    xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" \
    xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" \
    xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" \
    xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" \
    xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" \
    xmlns:wps=\"http://schemas.microsoft.com/office/word/2010/wordprocessingShape\"";
const HEAD: &str = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
/// The least a paragraph can be: what keeps tables apart and holds a section's end.
const LEAST: f64 = 1.0;

/// How a paragraph's lines are apart.
#[derive(Clone, Copy, Debug, PartialEq)]
enum Lead {
    /// As the font has it, times this.
    Times(f64),
    Exact(f64),
}

impl Lead {
    fn told(self) -> String {
        match self {
            #[allow(clippy::cast_possible_truncation)]
            Self::Times(n) => format!("w:line=\"{}\" w:lineRule=\"auto\"", (n * 240.0).round() as i64),
            Self::Exact(n) => format!("w:line=\"{}\" w:lineRule=\"exact\"", twips(n).max(1)),
        }
    }
}

#[derive(Clone, Debug)]
struct Words {
    style: Option<&'static str>,
    /// Its own page, or none.
    fresh: bool,
    /// List and level.
    item: Option<usize>,
    tabs: String,
    back: bool,
    before: f64,
    after: f64,
    lead: Lead,
    /// Left, right, and the first line's from the left.
    room: (f64, f64, f64),
    align: Align,
    runs: String,
    section: Option<String>,
    /// How high its lines are together, in points; none where it does not matter.
    high: f64,
}

impl Words {
    fn small() -> Self {
        Self { style: None, fresh: false, item: None, tabs: String::new(), back: false, before: 0.0, after: 0.0, lead: Lead::Exact(LEAST), room: (0.0, 0.0, 0.0), align: Align::Left, runs: String::new(), section: None, high: 0.0 }
    }

    fn write(&self, out: &mut String) {
        out.push_str("<w:p><w:pPr>");
        if let Some(style) = self.style {
            let _ = write!(out, "<w:pStyle w:val=\"{style}\"/>");
        }
        if self.fresh {
            out.push_str("<w:pageBreakBefore/>");
        }
        if let Some(list) = self.item {
            let _ = write!(out, "<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"{list}\"/></w:numPr>");
        }
        if !self.tabs.is_empty() {
            let _ = write!(out, "<w:tabs>{}</w:tabs>", self.tabs);
        }
        if self.back {
            out.push_str("<w:bidi/>");
        }
        let _ = write!(out, "<w:spacing w:before=\"{}\" w:after=\"{}\" {}/>", twips(self.before).max(0), twips(self.after).max(0), self.lead.told());
        let (left, right, first) = self.room;
        let (left, right) = if self.back { (right, left) } else { (left, right) };
        let (l, r, f) = (twips(left), twips(right), twips(first));
        if l != 0 || r != 0 || f != 0 || self.item.is_some() {
            let _ = write!(out, "<w:ind w:left=\"{l}\" w:right=\"{r}\"");
            if f < 0 {
                let _ = write!(out, " w:hanging=\"{}\"", -f);
            } else if f > 0 {
                let _ = write!(out, " w:firstLine=\"{f}\"");
            }
            out.push_str("/>");
        }
        let align = match (self.align, self.back) {
            (Align::Left, false) | (Align::Right, true) => "",
            (Align::Right, false) | (Align::Left, true) => "right",
            (Align::Center, _) => "center",
            (Align::Both, _) => "both",
        };
        if !align.is_empty() {
            let _ = write!(out, "<w:jc w:val=\"{align}\"/>");
        }
        if self.runs.is_empty() {
            out.push_str("<w:rPr><w:sz w:val=\"2\"/><w:szCs w:val=\"2\"/></w:rPr>");
        }
        if let Some(section) = &self.section {
            out.push_str(section);
        }
        out.push_str("</w:pPr>");
        out.push_str(&self.runs);
        out.push_str("</w:p>");
    }
}

enum Node {
    Words(Words),
    Table(String),
}

fn put(nodes: &[Node], out: &mut String) {
    for n in nodes {
        match n {
            Node::Words(w) => w.write(out),
            Node::Table(t) => out.push_str(t),
        }
    }
}

/// Where a part of the file keeps what it leads to: the pictures and links it names.
#[derive(Default)]
pub struct Links {
    list: String,
    known: HashMap<String, usize>,
    count: usize,
}

impl Links {
    pub fn add(&mut self, kind: &str, target: &str, outside: bool) -> usize {
        if let Some(n) = self.known.get(target) {
            return *n;
        }
        self.count += 1;
        let _ = write!(
            self.list, "<Relationship Id=\"rId{}\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/{kind}\" Target=\"{}\"{}/>",
            self.count, told(target), if outside { " TargetMode=\"External\"" } else { "" }
        );
        self.known.insert(target.to_owned(), self.count);
        self.count
    }

    fn file(&self) -> String {
        format!("{HEAD}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">{}</Relationships>", self.list)
    }
}

/// The page's edges and columns that text is set in.
#[derive(Clone, Debug, PartialEq)]
struct Frame {
    size: (f64, f64),
    top: f64,
    bottom: f64,
    /// From and to.
    columns: Vec<(f64, f64)>,
    /// The parts with the head and foot, of pages with odd numbers and of those with even ones.
    heads: [Option<Option<usize>>; 2],
    feet: [Option<Option<usize>>; 2],
    /// What its first page counts from, when that is not the next number, and whether in Nepali digits.
    number: Option<i64>,
    far: bool,
    /// How far the head and foot are from the page's edges.
    edges: (f64, f64),
    firm: (bool, bool),
    /// It starts on a page of its own.
    fresh: bool,
}

impl Frame {
    /// What follows needs no other section.
    fn holds(&self, o: &Self) -> bool {
        let alike = |a: &[Option<Option<usize>>; 2], b: &[Option<Option<usize>>; 2]| a.iter().zip(b).all(|(a, b)| a.is_none() || b.is_none() || a == b);
        let near = |a: f64, b: f64| (a - b).abs() < 3.0;
        near(self.top, o.top) && near(self.size.0, o.size.0) && near(self.size.1, o.size.1) && alike(&self.heads, &o.heads) && alike(&self.feet, &o.feet) && o.number.is_none() && self.far == o.far
            && self.columns.len() == o.columns.len() && self.columns.iter().zip(&o.columns).all(|(a, b)| near(a.0, b.0) && near(a.1, b.1))
    }

    fn told(&self) -> String {
        let mut out = String::from("<w:sectPr>");
        for (kind, held) in [("header", &self.heads), ("footer", &self.feet)] {
            for (i, side) in [(0, "default"), (1, "even")] {
                if let Some(n) = held[i].or(held[1 - i]).flatten() {
                    let _ = write!(out, "<w:{kind}Reference w:type=\"{side}\" r:id=\"rId{n}\"/>");
                }
            }
        }
        let _ = write!(out, "<w:type w:val=\"{}\"/>", if self.fresh { "nextPage" } else { "continuous" });
        let (w, h) = self.size;
        let turned = if w > h { " w:orient=\"landscape\"" } else { "" };
        let (left, right) = (self.columns[0].0, w - self.columns[self.columns.len() - 1].1);
        let _ = write!(
            out, "<w:pgSz w:w=\"{}\" w:h=\"{}\"{turned}/><w:pgMar w:top=\"{}\" w:right=\"{}\" w:bottom=\"{}\" w:left=\"{}\" w:header=\"{}\" w:footer=\"{}\" w:gutter=\"0\"/>",
            twips(w), twips(h), if self.firm.0 { -twips(self.top).max(1) } else { twips(self.top) }, twips(right).max(0), if self.firm.1 { -twips(h - self.bottom).max(1) } else { twips(h - self.bottom).max(0) }, twips(left).max(0), twips(self.edges.0).max(0), twips(self.edges.1).max(0)
        );
        if self.number.is_some() || self.far {
            out.push_str("<w:pgNumType");
            if self.far {
                out.push_str(" w:fmt=\"hindiNumbers\"");
            }
            if let Some(n) = self.number {
                let _ = write!(out, " w:start=\"{}\"", n.max(0));
            }
            out.push_str("/>");
        }
        if self.columns.len() > 1 {
            let _ = write!(out, "<w:cols w:num=\"{}\" w:equalWidth=\"0\">", self.columns.len());
            for (i, c) in self.columns.iter().enumerate() {
                let space = self.columns.get(i + 1).map_or(0.0, |n| n.0 - c.1);
                let _ = write!(out, "<w:col w:w=\"{}\" w:space=\"{}\"/>", twips(c.1 - c.0), twips(space).max(0));
            }
            out.push_str("</w:cols>");
        }
        out.push_str("</w:sectPr>");
        out
    }
}

struct Writer<'a> {
    read: &'a Read,
    zip: Zip,
    links: Links,
    lists: Lists,
    pictures: Pictures<'a>,
    /// How most of the text looks: the file's own style.
    usual: Look,
    /// How the headings of each level look.
    levels: Vec<Look>,
    /// What the paragraph at hand would look like by its style.
    base: Look,
    /// Names of the paragraphs that links lead to, by page and place.
    places: HashMap<(usize, u64), usize>,
    /// The same by what the links say.
    goals: HashMap<String, usize>,
    /// Pages with even numbers have heads of their own.
    sides: bool,
    /// The fonts for Nepali and Hindi that are in use, plain or bold.
    fonts: BTreeSet<(&'static str, bool)>,
    /// Heads and feet that are written, by what they hold.
    edges: HashMap<String, usize>,
    kinds: String,
    shapes: usize,
}

/// Writes what was read.
///
/// # Errors
/// What libqpdf says when a picture cannot be read.
pub fn write(doc: &Doc, read: &Read, painter: &mut dyn Painter, going: &mut dyn FnMut(f64) -> bool) -> Result<Option<Vec<u8>>, Error> {
    let doc = read.flat.as_ref().unwrap_or(doc);
    let mut w = Writer {
        read,
        zip: Zip::default(),
        links: Links::default(),
        lists: Lists::default(),
        pictures: Pictures::new(doc, read, painter),
        usual: read.usual.clone(),
        levels: levels(&read.sheets),
        base: read.usual.clone(),
        places: HashMap::new(),
        goals: HashMap::new(),
        sides: false,
        fonts: BTreeSet::new(),
        edges: HashMap::new(),
        kinds: String::new(),
        shapes: 0,
    };
    w.goals();
    w.links.add("styles", "styles.xml", false);
    w.links.add("numbering", "numbering.xml", false);
    w.links.add("settings", "settings.xml", false);
    let Some(body) = w.body(going) else { return Ok(None) };
    Ok(Some(w.finish(&body)))
}

const HEADINGS: [&str; 6] = ["Heading1", "Heading2", "Heading3", "Heading4", "Heading5", "Heading6"];

/// How most headings of each level look.
fn levels(sheets: &[Sheet]) -> Vec<Look> {
    let mut count: Vec<HashMap<String, (usize, Look)>> = Vec::new();
    for p in sheets.iter().flat_map(|s| &s.bands).flat_map(|b| &b.columns).flat_map(|c| &c.pieces) {
        let Piece::Para(p) = p else { continue };
        if p.heading == 0 {
            continue;
        }
        let Some(look) = p.runs.iter().find(|r| r.text.chars().any(char::is_alphanumeric)).map(|r| &r.look) else { continue };
        let look = Look { family: look.family.clone(), size: fit::halves(look.size), bold: look.bold, italic: look.italic, rgb: look.rgb, ..Look::default() };
        count.resize_with(count.len().max(usize::from(p.heading)), HashMap::new);
        count[usize::from(p.heading) - 1].entry(format!("{look:?}")).or_insert((0, look)).0 += 1;
    }
    count.into_iter().map(|c| c.into_iter().max_by(|a, b| a.1.0.cmp(&b.1.0).then_with(|| b.0.cmp(&a.0))).map(|c| c.1.1).unwrap_or_default()).collect()
}

/// All links that lead to a place of the document.
fn inside<'a>(pieces: &'a [Piece], out: &mut Vec<&'a str>) {
    for p in pieces {
        match p {
            Piece::Para(p) => out.extend(p.runs.iter().filter_map(|r| r.look.link.as_deref()).filter(|l| l.starts_with('#'))),
            Piece::Table(t) => t.cells.iter().for_each(|c| inside(&c.pieces, out)),
            Piece::Picture(_) => {}
        }
    }
}

/// Every paragraph, in tables too.
fn every<'a>(pieces: &'a [Piece], out: &mut Vec<&'a Para>) {
    for p in pieces {
        match p {
            Piece::Para(p) => out.push(p),
            Piece::Table(t) => t.cells.iter().for_each(|c| every(&c.pieces, out)),
            Piece::Picture(_) => {}
        }
    }
}

impl Writer<'_> {
    /// Finds the paragraphs that links lead to.
    fn goals(&mut self) {
        let mut all = Vec::new();
        for c in self.read.sheets.iter().flat_map(|s| &s.bands).flat_map(|b| &b.columns) {
            inside(&c.pieces, &mut all);
        }
        for goal in all {
            if self.goals.contains_key(goal) {
                continue;
            }
            let Some((page, y)) = goal[1..].split_once(':').and_then(|(p, y)| Some((p.parse::<usize>().ok()?, y.parse::<f64>().ok()?))) else { continue };
            let Some(n) = self.read.pages.iter().position(|p| *p == page) else { continue };
            let mut paras = Vec::new();
            for c in self.read.sheets[n].bands.iter().flat_map(|b| &b.columns) {
                every(&c.pieces, &mut paras);
            }
            // The first one that begins there or lower.
            let far = |p: &Para| { let d = p.area()[1] - y; if d < -4.0 { 1000.0 - d } else { d } };
            let Some(p) = paras.into_iter().min_by(|a, b| far(a).total_cmp(&far(b))) else { continue };
            let next = self.places.len() + 1;
            let id = *self.places.entry((n, p.lines[0].2.to_bits())).or_insert(next);
            self.goals.insert(goal.to_owned(), id);
        }
    }

    fn body(&mut self, going: &mut dyn FnMut(f64) -> bool) -> Option<String> {
        let sheets = &self.read.sheets;
        let margins = Margins::of(sheets);
        let mut nodes: Vec<Node> = Vec::new();
        let mut open: Option<Frame> = None;
        let mut out = String::new();
        // What the next page's number is by itself.
        let mut next = 1;
        #[allow(clippy::cast_precision_loss)]
        for (n, sheet) in sheets.iter().enumerate() {
            if !going(n as f64 / sheets.len() as f64) {
                return None;
            }
            put(&nodes[..nodes.len().saturating_sub(1)], &mut out);
            nodes.drain(..nodes.len().saturating_sub(1));
            let mut m = margins.of_page(sheet);
            // All parts of a page have the same margins: not every program lets them change on it.
            (m.left, m.right) = sheet.bands.iter().filter(|b| b.columns.len() > 1).flat_map(|b| columns(b, (m.left, m.right), sheet)).fold((m.left, m.right), |e, c| (e.0.min(c.0), e.1.max(c.1.min(sheet.size.0 - 1.0))));
            let head = self.edge(n, &sheet.head, true, &m);
            let foot = self.edge(n, &sheet.foot, false, &m);
            let own = sheet.number.map_or(next, |s| s.0);
            let number = (own != next).then_some(own);
            next = own + 1;
            let side = usize::from(own.rem_euclid(2) == 0);
            let mut heads = [None; 2];
            let mut feet = [None; 2];
            (heads[side], feet[side]) = (Some(head), Some(foot));
            let empty = [Band { y0: 0.0, y1: sheet.size.1, columns: Vec::new() }];
            let bands = if sheet.bands.is_empty() { &empty[..] } else { &sheet.bands };
            let mut low = m.top;
            let mut loose = self.loose(n, sheet);
            for (b, band) in bands.iter().enumerate() {
                let frame = Frame { size: sheet.size, top: m.top, bottom: m.bottom, columns: columns(band, (m.left, m.right), sheet), heads, feet, number: number.filter(|_| b == 0), far: sheet.number.is_some_and(|s| s.1), edges: m.edges, firm: m.firm, fresh: b == 0 };
                let same = open.as_ref().is_some_and(|o| o.holds(&frame));
                let mut fresh = false;
                if same {
                    fresh = b == 0;
                    if let Some(o) = &mut open {
                        (o.heads[side], o.feet[side]) = (Some(head), Some(foot));
                        self.sides |= o.heads[0].is_some() && o.heads[1].is_some() && (o.heads[0] != o.heads[1] || o.feet[0] != o.feet[1]);
                    }
                } else {
                    if let Some(old) = open.take() {
                        close(&mut nodes, &old);
                    }
                    open = Some(frame);
                }
                let columns = open.as_ref().map(|f| f.columns.clone()).unwrap_or_default();
                if columns.len() > 1 {
                    // What all columns have above them stands before them: a column's own first gap is not kept everywhere.
                    let top = band.columns.iter().filter_map(|c| c.pieces.first()).map(|p| if let Piece::Para(p) = p { p.lines[0].2 - 1.02 * p.size } else { p.area(&sheet.pictures)[1] - 1.0 }).fold(f64::MAX, f64::min);
                    let gap = top - low;
                    if gap > 1.0 && gap < sheet.size.1 {
                        let at_top = b == 0;
                        match nodes.last_mut() {
                            Some(Node::Words(w)) if !at_top && !same => w.after += gap,
                            _ if !at_top && !same => nodes.push(Node::Words(Words { lead: Lead::Exact(gap), ..Words::small() })),
                            _ => {}
                        }
                        if !at_top && !same {
                            low = top;
                        }
                    }
                }
                let start = low;
                for (c, room) in columns.iter().enumerate() {
                    let pieces = band.columns.get(c).map(|c| &c.pieces[..]).unwrap_or_default();
                    let (mut held, end) = self.pieces(n, pieces, *room, start, false);
                    low = low.max(end);
                    if fresh || columns.len() > 1 || !loose.is_empty() || held.is_empty() {
                        if !matches!(held.first(), Some(Node::Words(_))) {
                            held.insert(0, Node::Words(Words::small()));
                        }
                        // Room above the first line of a page or column gets lost; an empty line of that height stays.
                        if (fresh || columns.len() > 1) && let Some(Node::Words(w)) = held.first_mut() && w.before > 2.0 {
                            let gap = std::mem::take(&mut w.before);
                            held.insert(0, Node::Words(Words { lead: Lead::Exact(gap), ..Words::small() }));
                        }
                        if let Some(Node::Words(w)) = held.first_mut() {
                            w.fresh = std::mem::take(&mut fresh);
                            let turn = if c > 0 { "<w:r><w:br w:type=\"column\"/></w:r>" } else { "" };
                            w.runs = format!("{turn}{}{}", std::mem::take(&mut loose), w.runs);
                        }
                    }
                    join(&mut nodes, held);
                }
            }
        }
        // The last section belongs to the whole and not to a paragraph.
        if !matches!(nodes.last(), Some(Node::Words(_))) {
            nodes.push(Node::Words(Words::small()));
        }
        put(&nodes, &mut out);
        out.push_str(&open.map(|f| f.told()).unwrap_or_default());
        Some(out)
    }

    /// Pieces one after the other, from `low` down, and where they end.
    fn pieces(&mut self, page: usize, pieces: &[Piece], room: (f64, f64), mut low: f64, cell: bool) -> (Vec<Node>, f64) {
        let mut out: Vec<Node> = Vec::new();
        for (i, piece) in pieces.iter().enumerate() {
            match piece {
                Piece::Para(p) => {
                    let (words, top, high) = self.para(page, p, room, low, cell);
                    let before = (top - low).max(0.0);
                    // What had to go lower than it was leaves no less room after it.
                    low = low.max(top) + high;
                    out.push(Node::Words(Words { before, high, ..words }));
                }
                Piece::Picture(n) => {
                    let area = self.read.sheets[page].pictures[*n].area;
                    let Some(run) = self.pictures.inline(page, *n, &mut self.links, &mut self.zip) else { continue };
                    let before = (area[1] - low).max(0.0);
                    low = low.max(area[1]) + area[3] - area[1];
                    out.push(Node::Words(Words { before, lead: Lead::Times(1.0), room: (area[0] - room.0, (room.1 - area[2]).min(0.0), 0.0), runs: format!("<w:r><w:rPr><w:sz w:val=\"2\"/></w:rPr>{run}</w:r>"), ..Words::small() }));
                }
                Piece::Table(t) => {
                    let area = t.area();
                    let gap = area[1] - low;
                    match out.last_mut() {
                        Some(Node::Words(w)) => w.after += gap.max(0.0),
                        // Two tables that touch would be one; and a gap needs something that makes it.
                        _ if i > 0 || gap > 1.0 => out.push(Node::Words(Words { lead: Lead::Exact(gap.max(LEAST)), ..Words::small() })),
                        _ => {}
                    }
                    low = low.max(area[1]) + area[3] - area[1];
                    let told = self.table(page, t, room.0);
                    out.push(Node::Table(told));
                }
            }
        }
        (out, low)
    }

    /// A paragraph, where it starts and how high it is.
    fn para(&mut self, page: usize, p: &Para, room: (f64, f64), low: f64, cell: bool) -> (Words, f64, f64) {
        let (mut words, top, high) = self.set(page, p, room, low, cell);
        self.base = self.usual.clone();
        words.style = HEADINGS.get(usize::from(p.heading).wrapping_sub(1)).copied();
        if let Some(n) = self.places.get(&(page, p.lines[0].2.to_bits())) {
            words.runs = format!("<w:bookmarkStart w:id=\"{n}\" w:name=\"place{n}\"/><w:bookmarkEnd w:id=\"{n}\"/>{}", words.runs);
        }
        (words, top, high)
    }

    fn set(&mut self, page: usize, p: &Para, room: (f64, f64), low: f64, cell: bool) -> (Words, f64, f64) {
        self.base = if p.heading > 0 { self.levels.get(usize::from(p.heading) - 1).unwrap_or(&self.usual).clone() } else { self.usual.clone() };
        let largest = p.runs.iter().filter(|r| !r.text.trim().is_empty()).max_by(|a, b| a.look.size.total_cmp(&b.look.size));
        let (size, family) = largest.map_or((p.size, "Arial"), |r| (r.look.size, r.look.family.as_str()));
        // The size that the file will say: it knows halves of a point.
        let size = fit::halves(size);
        let fit = fit::fit(p, &self.read.sheets[page].faces, if matches!(p.align, Align::Center | Align::Right) { p.lines.iter().map(|l| l.1 - l.0).fold(0.0, f64::max) } else { p.lines.iter().map(|l| l.1).fold(f64::MIN, f64::max) - p.x0 },
            if !cell || !p.stops.is_empty() { f64::MAX } else if p.align == Align::Right { p.x1 - room.0 - 1.0 } else if p.align == Align::Center { room.1 - room.0 - 1.0 } else { room.1 - p.x0.max(room.0) - 1.0 });
        let long = p.lines.iter().map(|l| l.1 - l.0).fold(0.0, f64::max);
        let held = fit::held(p, &self.read.sheets[page].faces, if matches!(p.align, Align::Center | Align::Right) { long } else { p.lines.iter().map(|l| l.1).fold(f64::MIN, f64::max) - p.x0 }, fit);
        let mut parted = Vec::new();
        if !held.is_empty() {
            let mut n = 0;
            for r in &p.runs {
                let text = r.text.chars().map(|c| { n += 1; if held.contains(&(n - 1)) { '\n' } else { c } }).collect();
                parted.push(Run { text, look: r.look.clone() });
            }
        }
        let runs = if held.is_empty() { &p.runs } else { &parted };
        let joining = p.runs.iter().any(|r| r.text.chars().any(complex));
        let (own, below) = natural(family);
        let (lead, step) = if p.lines.len() < 2 || p.lead < 0.3 * size {
            // No higher than the room above it, or everything after it would go down.
            let usual = if joining { 1.35 * size } else { own * size };
            let free = p.lines[0].2 - low;
            let foot = if joining { 0.27 } else { below / own };
            let step = usual.min((free / (1.0 - foot)).max(0.6 * usual));
            if joining { (Lead::Exact(step), step) } else { (Lead::Times(step / usual), step) }
        } else if joining {
            (Lead::Exact(p.lead), p.lead)
        } else {
            (Lead::Times(p.lead / (own * size)), p.lead)
        };
        let below = if joining { 0.27 * step } else { below * size * (step / (own * size)).min(1.0) };
        let top = p.lines[0].2 - (step - below);
        #[allow(clippy::cast_precision_loss)]
        let high = step * p.lines.len() as f64;
        let widest = p.lines.iter().map(|l| l.1).fold(f64::MIN, f64::max);
        let alone = p.lines.len() == 1;
        // The lines around a cell take some of its room in some programs.
        let slack = |s: f64| if cell { s + 1.0 } else { s };
        // Lines are to break where they did, also where the letters come out a little wider or narrower.
        let slack = if fit == Fit::default() && p.align != Align::Right { ((p.tight - widest) / 2.0).clamp(0.0, if p.align == Align::Both { 1.0 } else { 0.03 * (widest - p.x0).max(1.0) + if cell { 2.0 } else { 0.5 } }) } else { slack(fit.room + 0.2) };
        let right = match p.align {
            _ if p.back => 0.0,
            // A line alone stays one, also with letters that come out wider.
            Align::Left if alone => (room.1 - widest - 0.03 * (widest - p.x0)).min(0.0),
            Align::Left if p.tight == f64::MAX => (room.1 - widest - 2.0).min(0.0),
            Align::Left | Align::Both => room.1 - widest - slack,
            Align::Center | Align::Right => room.1 - p.x1,
        };
        let mut left = p.x0 - room.0;
        let mut first = p.first - p.x0;
        if matches!(p.align, Align::Center | Align::Right) || p.back {
            first = 0.0;
        }
        if p.align == Align::Center {
            // The middle is what counts: as much room as there is on both sides of it.
            let mid = f64::midpoint(p.x0, p.x1);
            let half = if alone { (mid - room.0).min(room.1 - mid).max(0.52 * (widest - p.lines[0].0)) } else if fit == Fit::default() { (p.x1 - p.x0) / 2.0 + slack } else { long / 2.0 + slack };
            left = mid - half - room.0;
            let right = room.1 - mid - half;
            let mut said = String::new();
            if let Some((sign, _)) = &p.sign {
                said = format!("{}<w:r><w:t xml:space=\"preserve\"> </w:t></w:r>", self.all(sign, Fit::default()));
            }
            said.push_str(&self.all(runs, fit));
            return (Words { room: (left, right, 0.0), align: p.align, lead, runs: said, ..Words::small() }, top, high);
        }
        if p.align == Align::Right && alone {
            left = 0.0_f64.min(left - 0.04 * (p.x1 - p.x0));
        } else if p.align == Align::Right {
            left = p.x1 - long - slack - room.0;
        }
        let mut words = Words { room: (left, right, first), align: p.align, lead, back: p.back, ..Words::small() };
        if let Some((sign, x)) = &p.sign {
            // The sign hangs before the text; where later lines go under it, only the first line has a gap after it.
            words.room = (p.x0 - room.0, right, x - p.x0);
            let look = sign.first().map(|r| self.look(&r.look, &r.text, Fit::default())).unwrap_or_default();
            let text: String = sign.iter().map(|r| r.text.as_str()).collect();
            if let Some(list) = self.lists.item(&text, &look, [words.room.0, words.room.0 + words.room.2, p.first - room.0], cell) {
                words.item = Some(list);
            } else {
                words.runs = format!("{}<w:r><w:tab/></w:r>", self.all(sign, Fit::default()));
                let _ = write!(words.tabs, "<w:tab w:val=\"left\" w:pos=\"{}\"/>", twips(p.first - room.0));
            }
        }
        for s in &p.stops {
            let _ = write!(words.tabs, "<w:tab w:val=\"{}\"{} w:pos=\"{}\"/>", if s.ends { "right" } else { "left" }, if s.dots { " w:leader=\"dot\"" } else { "" }, twips(s.at - room.0));
        }
        words.runs.push_str(&self.all(runs, fit));
        (words, top, high)
    }

    /// Runs with their letters as `fit` says.
    fn all(&mut self, runs: &[Run], fit: Fit) -> String {
        let mut out = String::new();
        let mut open: Option<&str> = None;
        for r in runs {
            let to = r.look.link.as_deref();
            if to != open {
                if open.is_some() {
                    out.push_str("</w:hyperlink>");
                }
                if let Some(goal) = to.filter(|t| t.starts_with('#')) {
                    match self.goals.get(goal) {
                        Some(n) => { let _ = write!(out, "<w:hyperlink w:anchor=\"place{n}\">"); }
                        None => out.push_str("<w:hyperlink>"),
                    }
                } else if let Some(to) = to {
                    let n = self.links.add("hyperlink", to, true);
                    let _ = write!(out, "<w:hyperlink r:id=\"rId{n}\">");
                }
                open = to;
            }
            // Word has one font for each kind of script in a run, and wants to be told which kind it is.
            for part in script::parts(&r.text) {
                let look = self.look(&r.look, part, fit);
                let _ = write!(out, "<w:r>{look}");
                text(part, &r.look.family, &mut out);
                out.push_str("</w:r>");
            }
        }
        if open.is_some() {
            out.push_str("</w:hyperlink>");
        }
        out
    }

    /// What of a look differs from the file's own style.
    fn look(&mut self, l: &Look, text: &str, fit: Fit) -> String {
        let mut out = String::from("<w:rPr>");
        let kind = script::of(text);
        let usual = self.base.clone();
        let usual = &usual;
        if kind == script::Kind::Joining || kind == script::Kind::Wide || l.family != usual.family {
            let far = script::family(text, l);
            if far == shape::SANS || far == shape::SERIF {
                self.fonts.insert((far, l.bold));
            }
            let family = told(&l.family);
            let _ = match kind {
                script::Kind::Joining => write!(out, "<w:rFonts w:ascii=\"{family}\" w:hAnsi=\"{family}\" w:cs=\"{far}\"/>"),
                script::Kind::Wide => write!(out, "<w:rFonts w:ascii=\"{family}\" w:hAnsi=\"{family}\" w:eastAsia=\"{far}\" w:hint=\"eastAsia\"/>"),
                script::Kind::Plain => write!(out, "<w:rFonts w:ascii=\"{family}\" w:hAnsi=\"{family}\" w:cs=\"{family}\"/>"),
            };
        }
        for (is, was, tag) in [(l.bold, usual.bold, "b"), (l.italic, usual.italic, "i")] {
            if is != was {
                let no = if is { "" } else { " w:val=\"0\"" };
                let _ = write!(out, "<w:{tag}{no}/><w:{tag}Cs{no}/>");
            }
        }
        if l.struck {
            out.push_str("<w:strike/>");
        }
        if l.rgb != usual.rgb {
            let _ = write!(out, "<w:color w:val=\"{:06X}\"/>", l.rgb);
        }
        #[allow(clippy::cast_possible_truncation)]
        let halves = (l.size * 2.0).round().max(2.0) as i64;
        let apart = if kind == script::Kind::Plain { twips(l.apart) + fit.apart } else { 0 };
        if apart != 0 {
            let _ = write!(out, "<w:spacing w:val=\"{apart}\"/>");
        }
        if fit.wide != 100 {
            let _ = write!(out, "<w:w w:val=\"{}\"/>", fit.wide);
        }
        #[allow(clippy::cast_possible_truncation)]
        if halves != (usual.size * 2.0).round() as i64 {
            let _ = write!(out, "<w:sz w:val=\"{halves}\"/><w:szCs w:val=\"{halves}\"/>");
        }
        if l.under {
            out.push_str("<w:u w:val=\"single\"/>");
        }
        if let Some(rgb) = l.behind {
            let _ = write!(out, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"{rgb:06X}\"/>");
        }
        match l.raised {
            1 => out.push_str("<w:vertAlign w:val=\"superscript\"/>"),
            -1 => out.push_str("<w:vertAlign w:val=\"subscript\"/>"),
            _ => {}
        }
        if kind == script::Kind::Joining {
            out.push_str(if script::back(text) { "<w:rtl/>" } else { "<w:cs/>" });
        }
        if out.len() == "<w:rPr>".len() {
            return String::new();
        }
        out.push_str("</w:rPr>");
        out
    }

    fn table(&mut self, page: usize, t: &Table, left: f64) -> String {
        let mut out = String::from("<w:tbl><w:tblPr>");
        let columns = t.xs.len() - 1;
        // Without lines nobody sees where it ends, and its longest line does not fill it to the last hair.
        let open = !t.ruled && t.cells.iter().filter(|c| c.column + c.across == columns).all(|c| c.fill.is_none() && c.edges.iter().all(Option::is_none));
        let mut more = t.clone();
        if open {
            more.xs[columns] += 8.0;
        }
        let t = &more;
        let wide = |a: usize, b: usize| twips(t.xs[b]) - twips(t.xs[a]);
        let _ = write!(
            out, "<w:tblW w:w=\"{}\" w:type=\"dxa\"/><w:tblInd w:w=\"{}\" w:type=\"dxa\"/><w:tblLayout w:type=\"fixed\"/>\
            <w:tblCellMar><w:left w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"0\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr><w:tblGrid>",
            wide(0, columns), twips(t.xs[0] - left)
        );
        for c in 0..columns {
            let _ = write!(out, "<w:gridCol w:w=\"{}\"/>", wide(c, c + 1));
        }
        out.push_str("</w:tblGrid>");
        let first = t.top_rows();
        for r in 0..t.ys.len() - 1 {
            // The line over a row comes on top of its height.
            let line = t.cells.iter().filter(|c| c.row == r).filter_map(|c| c.edges[0]).map(|e| e.0).fold(0.0, f64::max).min(1.0);
            let _ = write!(out, "<w:tr><w:trPr>{}<w:trHeight w:val=\"{}\" w:hRule=\"atLeast\"/>{}</w:trPr>", if t.data && t.ys[r + 1] - t.ys[r] < 150.0 { "<w:cantSplit/>" } else { "" }, twips(t.ys[r + 1] - t.ys[r] - line).max(1), if r < first { "<w:tblHeader/>" } else { "" });
            let mut c = 0;
            while c < columns {
                let Some(cell) = t.cells.iter().find(|k| (k.row..k.row + k.down).contains(&r) && k.column <= c && c < k.column + k.across) else {
                    let _ = write!(out, "<w:tc><w:tcPr><w:tcW w:w=\"{}\" w:type=\"dxa\"/></w:tcPr>", wide(c, c + 1));
                    Words::small().write(&mut out);
                    out.push_str("</w:tc>");
                    c += 1;
                    continue;
                };
                let _ = write!(out, "<w:tc><w:tcPr><w:tcW w:w=\"{}\" w:type=\"dxa\"/>", wide(cell.column, cell.column + cell.across));
                if cell.across > 1 {
                    let _ = write!(out, "<w:gridSpan w:val=\"{}\"/>", cell.across);
                }
                if cell.down > 1 {
                    out.push_str(if cell.row == r { "<w:vMerge w:val=\"restart\"/>" } else { "<w:vMerge/>" });
                }
                if cell.edges.iter().any(Option::is_some) {
                    out.push_str("<w:tcBorders>");
                    for (name, i) in [("top", 0), ("left", 3), ("bottom", 2), ("right", 1)] {
                        if let Some((w, rgb)) = cell.edges[i] {
                            #[allow(clippy::cast_possible_truncation)]
                            let w = ((w * 8.0).round() as i64).clamp(2, 96);
                            let _ = write!(out, "<w:{name} w:val=\"single\" w:sz=\"{w}\" w:space=\"0\" w:color=\"{rgb:06X}\"/>");
                        }
                    }
                    out.push_str("</w:tcBorders>");
                }
                if let Some(rgb) = cell.fill {
                    let _ = write!(out, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"{rgb:06X}\"/>");
                }
                let mut held = Vec::new();
                if cell.row == r && !cell.pieces.is_empty() {
                    let room = cell.turn.area(t.room(cell));
                    if cell.turn != Turn::None {
                        let _ = write!(out, "<w:textDirection w:val=\"{}\"/>", if cell.turn == Turn::Up { "btLr" } else { "tbRl" });
                    }
                    let end;
                    (held, end) = self.pieces(page, &cell.pieces, (room[0], room[2]), room[1], true);
                    // What a font has below its letters makes no row higher than it was.
                    let mut over = if cell.turn == Turn::None { end - room[3] } else { 0.0 };
                    for node in held.iter_mut().rev() {
                        if let (Node::Words(w), true) = (node, over > 0.0) {
                            let less = w.before.min(over);
                            w.before -= less;
                            over -= less;
                        }
                    }
                    if let ([Node::Words(w)], true) = (held.as_mut_slice(), over > 0.0) && w.high > 0.0 {
                        let part = (1.0 - over / w.high).max(0.85);
                        w.lead = match w.lead { Lead::Times(x) => Lead::Times(x * part), Lead::Exact(x) => Lead::Exact(x * part) };
                    }
                    // Room above and below alike: it stays in the middle when the row grows.
                    let first = if let Some(Node::Words(w)) = held.first() { w.before } else { 0.0 };
                    if t.ruled && first > 1.5 && (first - (room[3] - end)).abs() < 0.25 * first + 2.5 {
                        out.push_str("<w:vAlign w:val=\"center\"/>");
                        if let Some(Node::Words(w)) = held.first_mut() {
                            w.before = 0.0;
                        }
                    }
                }
                out.push_str("</w:tcPr>");
                if !matches!(held.last(), Some(Node::Words(_))) {
                    held.push(Node::Words(Words::small()));
                }
                put(&held, &mut out);
                out.push_str("</w:tc>");
                c = cell.column + cell.across;
            }
            out.push_str("</w:tr>");
        }
        out.push_str("</w:tbl>");
        out
    }

    /// Pictures that lie behind the text, and lines and boxes that stay in their place.
    fn loose(&mut self, page: usize, sheet: &Sheet) -> String {
        let mut out = String::new();
        for &i in &sheet.loose {
            if let Some(run) = self.pictures.behind(page, i, &mut self.links, &mut self.zip) {
                let _ = write!(out, "<w:r>{run}</w:r>");
            }
        }
        for m in &sheet.marks {
            out.push_str(&self.mark(m));
        }
        out
    }

    fn mark(&mut self, m: &Mark) -> String {
        self.shapes += 1;
        let n = 10_000 + self.shapes;
        let a = m.area;
        let (w, h) = (emu((a[2] - a[0]).max(0.25)), emu((a[3] - a[1]).max(0.25)));
        let fill = m.fill.map_or_else(|| "<a:noFill/>".into(), |c| format!("<a:solidFill><a:srgbClr val=\"{c:06X}\"/></a:solidFill>"));
        let line = m.line.map_or_else(|| "<a:ln><a:noFill/></a:ln>".into(), |(w, c)| format!("<a:ln w=\"{}\"><a:solidFill><a:srgbClr val=\"{c:06X}\"/></a:solidFill></a:ln>", emu(w)));
        format!(
            "<w:r><mc:AlternateContent><mc:Choice Requires=\"wps\"><w:drawing>{}<wp:extent cx=\"{w}\" cy=\"{h}\"/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/><wp:wrapNone/>\
            <wp:docPr id=\"{n}\" name=\"Shape {n}\"/><wp:cNvGraphicFramePr/><a:graphic><a:graphicData uri=\"http://schemas.microsoft.com/office/word/2010/wordprocessingShape\">\
            <wps:wsp><wps:cNvSpPr/><wps:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"{w}\" cy=\"{h}\"/></a:xfrm><a:prstGeom prst=\"{}\"><a:avLst/></a:prstGeom>{fill}{line}</wps:spPr><wps:bodyPr/></wps:wsp>\
            </a:graphicData></a:graphic></wp:anchor></w:drawing></mc:Choice></mc:AlternateContent></w:r>",
            anchor(n, a[0], a[1]), if m.round { "roundRect" } else { "rect" }
        )
    }

    /// The part of the file with a page's head or foot, which pages that share it share.
    fn edge(&mut self, page: usize, edge: &Edge, top: bool, m: &Margins) -> Option<usize> {
        if edge.is_empty() {
            // Word goes on with the last section's when one has none.
            if self.edges.is_empty() {
                return None;
            }
        }
        let sheet = &self.read.sheets[page];
        let start = if top { m.edges.0 } else { sheet.size.1 - m.edges.1 };
        let mut links = std::mem::take(&mut self.links);
        let mut loose = String::new();
        for &i in &edge.pictures {
            if let Some(run) = self.pictures.behind(page, i, &mut self.links, &mut self.zip) {
                let _ = write!(loose, "<w:r>{run}</w:r>");
            }
        }
        for k in &edge.marks {
            loose.push_str(&self.mark(k));
        }
        // A line in the middle or at the right end says so: some programs measure an indent there in another way.
        let mut pieces = edge.pieces.clone();
        for piece in &mut pieces {
            if let Piece::Para(p) = piece
                && p.lines.len() == 1 && p.stops.is_empty() && p.sign.is_none() && !p.back
            {
                let (x0, x1) = (p.lines[0].0, p.lines[0].1);
                if (f64::midpoint(x0, x1) - f64::midpoint(m.left, m.right)).abs() < 8.0 && x0 > m.left + 12.0 {
                    (p.align, p.x0, p.x1) = (Align::Center, m.left, m.right);
                    p.lines[0] = (f64::midpoint(m.left, m.right) - (x1 - x0) / 2.0, f64::midpoint(m.left, m.right) + (x1 - x0) / 2.0, p.lines[0].2);
                } else if (x1 - m.right).abs() < 4.0 && x0 > m.left + 12.0 {
                    (p.align, p.x0, p.x1) = (Align::Right, m.left, m.right);
                }
            }
        }
        let (mut nodes, _) = self.pieces(page, &pieces, (m.left, m.right), start, false);
        if !matches!(nodes.last(), Some(Node::Words(_))) {
            nodes.push(Node::Words(Words::small()));
        }
        if let Some(Node::Words(w)) = nodes.iter_mut().find(|n| matches!(n, Node::Words(_))) {
            w.runs.insert_str(0, &loose);
        }
        let mut body = String::new();
        put(&nodes, &mut body);
        std::mem::swap(&mut links, &mut self.links);
        // The number of the page counts by itself.
        let key = body.split("name=\"Shape").map(|s| s.split_once('"').map_or(s, |s| s.1)).collect::<String>();
        if let Some(n) = self.edges.get(&key) {
            return Some(*n);
        }
        let (tag, kind) = if top { ("hdr", "header") } else { ("ftr", "footer") };
        let name = format!("{kind}{}.xml", self.edges.len() + 1);
        self.zip.add(&format!("word/{name}"), format!("{HEAD}<w:{tag} {SPACES} mc:Ignorable=\"\">{body}</w:{tag}>").as_bytes());
        self.zip.add(&format!("word/_rels/{name}.rels"), links.file().as_bytes());
        let _ = write!(self.kinds, "<Override PartName=\"/word/{name}\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.{kind}+xml\"/>");
        let n = self.links.add(kind, &name, false);
        self.edges.insert(key, n);
        Some(n)
    }

    /// Puts the fonts for Nepali and Hindi into the file.
    fn letters(&mut self) {
        if self.fonts.is_empty() {
            return;
        }
        let mut links = Links::default();
        let mut told = String::new();
        let mut count = 0_u8;
        for family in [shape::SANS, shape::SERIF] {
            let mut held = String::new();
            for (bold, tag) in [(false, "embedRegular"), (true, "embedBold")] {
                if !self.fonts.contains(&(family, bold)) {
                    continue;
                }
                let Some(data) = shape::file(family, bold) else { continue };
                count += 1;
                let (data, key) = shape::mixed(data, count);
                self.zip.add(&format!("word/fonts/font{count}.odttf"), &data);
                let n = links.add("font", &format!("fonts/font{count}.odttf"), false);
                let _ = write!(held, "<w:{tag} r:id=\"rId{n}\" w:fontKey=\"{key}\"/>");
            }
            if self.fonts.iter().any(|f| f.0 == family) {
                // A program that takes no fonts from files has this one.
                let _ = write!(told, "<w:font w:name=\"{family}\"><w:altName w:val=\"Nirmala UI\"/><w:charset w:val=\"00\"/><w:family w:val=\"auto\"/><w:pitch w:val=\"variable\"/>{held}</w:font>");
            }
        }
        self.zip.add("word/fontTable.xml", format!("{HEAD}<w:fonts {SPACES}>{told}</w:fonts>").as_bytes());
        self.zip.add("word/_rels/fontTable.xml.rels", links.file().as_bytes());
        self.links.add("fontTable", "fontTable.xml", false);
        self.kinds.push_str("<Override PartName=\"/word/fontTable.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.fontTable+xml\"/>\
            <Default Extension=\"odttf\" ContentType=\"application/vnd.openxmlformats-officedocument.obfuscatedFont\"/>");
    }

    fn finish(mut self, body: &str) -> Vec<u8> {
        self.letters();
        self.zip.add("word/document.xml", format!("{HEAD}<w:document {SPACES} mc:Ignorable=\"\"><w:body>{body}</w:body></w:document>").as_bytes());
        self.zip.add("word/_rels/document.xml.rels", self.links.file().as_bytes());
        self.zip.add("word/numbering.xml", format!("{HEAD}<w:numbering {SPACES}>{}</w:numbering>", self.lists.told()).as_bytes());
        self.base = self.usual.clone();
        let mut styles = String::new();
        for (i, look) in self.levels.clone().into_iter().enumerate() {
            let kind = self.look(&look, "", Fit::default());
            let _ = write!(
                styles, "<w:style w:type=\"paragraph\" w:styleId=\"{}\"><w:name w:val=\"heading {}\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:uiPriority w:val=\"9\"/><w:qFormat/><w:pPr><w:keepNext/><w:outlineLvl w:val=\"{i}\"/></w:pPr>{}</w:style>",
                HEADINGS[i.min(5)], i + 1, kind
            );
        }
        let u = &self.usual;
        let family = told(&u.family);
        #[allow(clippy::cast_possible_truncation)]
        let halves = (u.size * 2.0).round() as i64;
        self.zip.add("word/styles.xml", format!(
            "{HEAD}<w:styles {SPACES}><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"{family}\" w:hAnsi=\"{family}\" w:eastAsia=\"{family}\" w:cs=\"{family}\"/>{}<w:sz w:val=\"{halves}\"/><w:szCs w:val=\"{halves}\"/></w:rPr></w:rPrDefault>\
            <w:pPrDefault/></w:docDefaults><w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:qFormat/><w:pPr><w:widowControl w:val=\"0\"/></w:pPr></w:style>{styles}</w:styles>",
            if u.rgb == 0 { String::new() } else { format!("<w:color w:val=\"{:06X}\"/>", u.rgb) }
        ).as_bytes());
        self.zip.add("word/settings.xml", format!(
            "{HEAD}<w:settings {SPACES}>{}<w:defaultTabStop w:val=\"720\"/>{}<w:characterSpacingControl w:val=\"doNotCompress\"/><w:compat>\
            <w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat></w:settings>",
            if self.fonts.is_empty() { "" } else { "<w:embedTrueTypeFonts/><w:saveSubsetFonts/>" }, if self.sides { "<w:evenAndOddHeaders/>" } else { "" }
        ).as_bytes());
        self.zip.add("[Content_Types].xml", format!(
            "{HEAD}<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\
            <Default Extension=\"xml\" ContentType=\"application/xml\"/><Default Extension=\"png\" ContentType=\"image/png\"/><Default Extension=\"jpeg\" ContentType=\"image/jpeg\"/>\
            <Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>\
            <Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>\
            <Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>\
            <Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>{}</Types>", self.kinds
        ).as_bytes());
        self.zip.add("_rels/.rels", format!(
            "{HEAD}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\
            <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/></Relationships>"
        ).as_bytes());
        self.zip.finish()
    }
}

/// The start of a drawing with a place on its page.
pub fn anchor(n: usize, x: f64, y: f64) -> String {
    format!(
        "<wp:anchor distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" simplePos=\"0\" relativeHeight=\"{n}\" behindDoc=\"1\" locked=\"0\" layoutInCell=\"1\" allowOverlap=\"1\"><wp:simplePos x=\"0\" y=\"0\"/>\
        <wp:positionH relativeFrom=\"page\"><wp:posOffset>{}</wp:posOffset></wp:positionH><wp:positionV relativeFrom=\"page\"><wp:posOffset>{}</wp:posOffset></wp:positionV>",
        emu(x), emu(y)
    )
}

/// Text with its tabs, line ends and places where a word may part.
fn text(part: &str, family: &str, out: &mut String) {
    let mut rest = part;
    let sign = |c: char| matches!(u32::from(c), 0xf020..=0xf0ff);
    while !rest.is_empty() {
        let end = rest.find(|c| matches!(c, '\t' | '\n' | '\u{ad}' | NUMBER | COUNT) || sign(c)).unwrap_or(rest.len());
        if end > 0 {
            out.push_str("<w:t xml:space=\"preserve\">");
            push(out, &rest[..end]);
            out.push_str("</w:t>");
        }
        let Some(c) = rest[end..].chars().next() else { break };
        if sign(c) {
            let _ = write!(out, "<w:sym w:font=\"{}\" w:char=\"{:04X}\"/>", signs::own(family).unwrap_or("Symbol"), u32::from(c));
            rest = &rest[end + c.len_utf8()..];
            continue;
        }
        out.push_str(match c {
            '\t' => "<w:tab/>",
            '\n' => "<w:br/>",
            NUMBER => "<w:fldChar w:fldCharType=\"begin\"/><w:instrText xml:space=\"preserve\"> PAGE </w:instrText><w:fldChar w:fldCharType=\"separate\"/><w:t>1</w:t><w:fldChar w:fldCharType=\"end\"/>",
            COUNT => "<w:fldChar w:fldCharType=\"begin\"/><w:instrText xml:space=\"preserve\"> NUMPAGES </w:instrText><w:fldChar w:fldCharType=\"separate\"/><w:t>1</w:t><w:fldChar w:fldCharType=\"end\"/>",
            _ => "<w:softHyphen/>",
        });
        rest = &rest[end + c.len_utf8()..];
    }
}

/// Ends a section in its last paragraph.
fn close(nodes: &mut Vec<Node>, frame: &Frame) {
    if !matches!(nodes.last(), Some(Node::Words(w)) if w.section.is_none()) {
        nodes.push(Node::Words(Words::small()));
    }
    if let Some(Node::Words(w)) = nodes.last_mut() {
        w.section = Some(frame.told());
    }
}

fn join(nodes: &mut Vec<Node>, more: Vec<Node>) {
    if matches!((nodes.last(), more.first()), (Some(Node::Table(_)), Some(Node::Table(_)))) {
        nodes.push(Node::Words(Words::small()));
    }
    nodes.extend(more);
}

/// Where the columns of a band begin and end.
fn columns(band: &Band, (left, right): (f64, f64), sheet: &Sheet) -> Vec<(f64, f64)> {
    if band.columns.len() < 2 {
        return vec![(left, right)];
    }
    let mut out: Vec<(f64, f64)> = band.columns.iter().map(|c| {
        let areas: Vec<Area> = c.pieces.iter().map(|p| p.area(&sheet.pictures)).collect();
        let x0 = areas.iter().map(|a| a[0]).fold(f64::MAX, f64::min);
        let x1 = areas.iter().map(|a| a[2]).fold(f64::MIN, f64::max);
        if areas.is_empty() { (c.x0, c.x1) } else { (x0, x1) }
    }).collect();
    // The outer ones go as far as the page's text does: not every program lets the margins change on a page.
    if out[0].0 > left - 12.0 {
        out[0].0 = left;
    }
    let last = out.len() - 1;
    if out[last].1 < right + 12.0 {
        out[last].1 = right;
    }
    for i in 1..out.len() {
        out[i].0 = out[i].0.max(out[i - 1].1 + 1.0);
        out[i].1 = out[i].1.max(out[i].0 + 10.0);
    }
    out
}

/// How far the text goes on pages of one size.
#[derive(Clone, Debug)]
struct Margins {
    left: f64,
    right: f64,
    top: f64,
    bottom: f64,
    edges: (f64, f64),
    /// Whether the text begins and ends there whatever stands in the head and foot.
    firm: (bool, bool),
    size: (f64, f64),
    all: Vec<Margins>,
}

impl Margins {
    fn of(sheets: &[Sheet]) -> Self {
        let mut sizes: Vec<(f64, f64)> = Vec::new();
        for s in sheets {
            if !sizes.contains(&s.size) {
                sizes.push(s.size);
            }
        }
        let all: Vec<Self> = sizes.iter().map(|size| Self::one(*size, &sheets.iter().filter(|s| s.size == *size).collect::<Vec<_>>())).collect();
        let first = all.first().cloned().unwrap_or(Self { left: 72.0, right: 540.0, top: 72.0, bottom: 720.0, edges: (36.0, 36.0), firm: (false, false), size: (612.0, 792.0), all: Vec::new() });
        Self { all, ..first }
    }

    fn one(size: (f64, f64), sheets: &[&Sheet]) -> Self {
        let mut lefts: Vec<f64> = Vec::new();
        let mut rights: Vec<f64> = Vec::new();
        let (mut top, mut bottom) = (size.1, 0.0_f64);
        let (mut head, mut foot) = (size.1, size.1);
        let (mut under, mut over) = (0.0_f64, size.1);
        for s in sheets {
            let areas: Vec<Area> = s.bands.iter().flat_map(|b| &b.columns).flat_map(|c| &c.pieces).map(|p| p.area(&s.pictures)).collect();
            if let Some(a) = areas.iter().copied().reduce(crate::office::page::joined) {
                lefts.push(a[0]);
                rights.push(a[2]);
                top = top.min(a[1]);
                bottom = bottom.max(a[3]);
            }
            for p in &s.head.pieces {
                let a = p.area(&s.pictures);
                head = head.min(a[1]);
                under = under.max(a[3]);
            }
            for p in &s.foot.pieces {
                let a = p.area(&s.pictures);
                foot = foot.min(size.1 - a[3]);
                over = over.min(a[1]);
            }
        }
        // What most pages have, so that few paragraphs need an indent.
        let common = |mut v: Vec<f64>, other: f64| {
            v.sort_by(f64::total_cmp);
            v.get(v.len() / 2).copied().unwrap_or(other)
        };
        let left = common(lefts, 72.0).min(size.0 - 40.0).max(0.0);
        let right = common(rights, size.0 - 72.0).max(left + 20.0).min(size.0.max(left + 1.0));
        let top = (top - 3.0).clamp(1.0, 0.8 * size.1);
        // A line more than there was must not make a page more: every page begins where it is told to.
        let room = (bottom + 40.0).min(over - 6.5).min(size.1 - 6.0).max((bottom + 14.0).min(size.1 - 6.0)).max(top + 20.0).min(size.1 - 1.0);
        // Heads and feet close to the text would push it away, if they were allowed to.
        let firm = (under > 0.0 && under + 6.0 > top, over < size.1 && over - 6.0 < room);
        Self { left, right, top, bottom: room, firm, edges: (if head < size.1 { head.max(0.0) } else { 20.0 }, if foot < size.1 { foot.max(0.0) } else { 20.0 }), size, all: Vec::new() }
    }

    fn of_page(&self, s: &Sheet) -> Self {
        let mut m = self.all.iter().find(|m| m.size == s.size).cloned().unwrap_or_else(|| self.clone());
        // Where a page's text begins above the heads of others, each page has a top of its own.
        let own = s.bands.iter().flat_map(|b| &b.columns).flat_map(|c| &c.pieces).map(|p| p.area(&s.pictures)[1]).reduce(f64::min);
        if m.firm.0 && let Some(own) = own {
            let head = s.head.pieces.iter().map(|p| p.area(&s.pictures)).reduce(crate::office::page::joined);
            m.top = (own - 3.0).clamp(1.0, 0.8 * s.size.1);
            m.firm.0 = head.is_some_and(|h| h[3] + 6.0 > m.top);
            m.edges.0 = head.map_or(20.0, |h| h[1].max(0.0)).min(m.top);
        }
        m.edges.1 = m.edges.1.min(s.size.1 - m.bottom);
        m
    }
}
