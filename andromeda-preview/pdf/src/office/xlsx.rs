//! Writes the tables of a document as an Excel file: a sheet to each, with real numbers and dates where they can be
//! read in one way only, and everything else as the text it is.

use crate::edit::layout::Align;
use crate::office::figures::{self, Figure, Habit};
use crate::office::grid::{Grid, Item, figure, grids};
use crate::office::page::{Look, Why, nepali};
use crate::office::table::{Edge, Turn};
use crate::office::xml::told;
use crate::office::zip::Zip;
use crate::office::{Place, Read};
use std::collections::HashMap;
use std::fmt::Write as _;

const HEAD: &str = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
const MAIN: &str = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
const LINKS: &str = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
/// Excel opens a file with no more than this.
const FORMATS: usize = 200;
const HIGHEST: f64 = 409.0;
const WIDEST: f64 = 255.0;

/// An Excel file, and the places to look at.
pub struct Made {
    pub bytes: Vec<u8>,
    pub sheets: usize,
    pub places: Vec<Place>,
}

/// Things that are told once and then by their number.
struct Kept {
    all: Vec<String>,
    at: HashMap<String, usize>,
}

impl Kept {
    fn new(first: &[&str]) -> Self {
        let mut out = Self { all: Vec::new(), at: HashMap::new() };
        for f in first {
            out.number((*f).to_owned());
        }
        out
    }

    fn number(&mut self, one: String) -> usize {
        if let Some(n) = self.at.get(&one) {
            return *n;
        }
        self.at.insert(one.clone(), self.all.len());
        self.all.push(one);
        self.all.len() - 1
    }
}

struct Writer<'a> {
    read: &'a Read,
    habit: Habit,
    texts: Kept,
    formats: Kept,
    fonts: Kept,
    fills: Kept,
    borders: Kept,
    looks: Kept,
    places: Vec<Place>,
    /// The cells of the sheet in hand that lead somewhere.
    links: Vec<(String, String)>,
}

/// The letters of a column.
fn letters(mut column: usize) -> String {
    let mut out = Vec::new();
    loop {
        out.push(b'A' + u8::try_from(column % 26).unwrap_or(0));
        if column < 26 {
            break;
        }
        column = column / 26 - 1;
    }
    out.reverse();
    String::from_utf8(out).unwrap_or_default()
}

/// The formats that Excel has a number for.
fn own(format: &str) -> Option<usize> {
    [("0", 1), ("0.00", 2), ("#,##0", 3), ("#,##0.00", 4), ("0%", 9), ("0.00%", 10)].iter().find(|f| f.0 == format).map(|f| f.1)
}

/// How wide Excel has to make a column for so many points.
fn wide(points: f64) -> f64 {
    ((points * 96.0 / 72.0 - 5.0) / 7.0).clamp(1.0, WIDEST)
}

/// About how wide text is, in points.
fn room(text: &str, look: &Look) -> f64 {
    let ems: f64 = text.chars().map(|c| match c {
        c if c.is_ascii_digit() => 0.6,
        ' ' | '.' | ',' | ':' | ';' | '\'' | '|' | 'i' | 'l' | 'j' | '/' | '(' | ')' => 0.29,
        c if c.is_uppercase() => 0.68,
        c if nepali(c) => 0.45,
        _ => 0.53,
    }).sum();
    ems * look.size * if look.bold { 1.07 } else { 1.0 }
}

impl Writer<'_> {
    /// The words of a cell, each part with its own look where they differ.
    fn words(&mut self, one: &Item) -> usize {
        let plain = |t: &str| format!("<t xml:space=\"preserve\">{}</t>", told(t));
        let like = |a: &Look, b: &Look| (a.bold, a.italic, a.under, a.struck, a.rgb, a.size.to_bits()) == (b.bold, b.italic, b.under, b.struck, b.rgb, b.size.to_bits()) && a.family == b.family;
        let text = if one.runs.iter().all(|r| like(&r.1, &one.look)) {
            plain(&format!("{}{}", one.text, one.marks))
        } else {
            let runs: String = one.runs.iter().map(|(t, look)| format!("<r><rPr>{}</rPr>{}</r>", self.font_of(look, t).replace("<name ", "<rFont "), plain(t))).collect();
            if one.marks.is_empty() { runs } else { format!("{runs}<r>{}</r>", plain(&one.marks)) }
        };
        self.texts.number(text)
    }

    fn font(&mut self, look: &Look, text: &str) -> usize {
        let out = self.font_of(look, text);
        self.fonts.number(out)
    }

    fn font_of(&self, look: &Look, text: &str) -> String {
        let usual = &self.read.usual;
        let family = if text.chars().any(nepali) { look.nepali_or() } else if look.family.is_empty() { usual.family.as_str() } else { look.family.as_str() };
        let size = if look.size > 0.0 { look.size } else { usual.size };
        let mut out = String::new();
        for (on, tag) in [(look.bold, "<b/>"), (look.italic, "<i/>"), (look.struck, "<strike/>"), (look.under, "<u/>")] {
            if on {
                out.push_str(tag);
            }
        }
        let _ = write!(out, "<sz val=\"{}\"/><color rgb=\"FF{:06X}\"/><name val=\"{}\"/>", (size * 2.0).round() / 2.0, look.rgb, told(family));
        out
    }

    fn border(&mut self, edges: &[Edge; 4]) -> usize {
        let side = |tag: &str, e: &Edge| match e {
            Some((w, rgb)) => format!("<{tag} style=\"{}\"><color rgb=\"FF{rgb:06X}\"/></{tag}>", if *w < 0.35 { "hair" } else if *w < 1.1 { "thin" } else if *w < 2.2 { "medium" } else { "thick" }),
            None => format!("<{tag}/>"),
        };
        let out = format!("{}{}{}{}<diagonal/>", side("left", &edges[3]), side("right", &edges[1]), side("top", &edges[0]), side("bottom", &edges[2]));
        self.borders.number(out)
    }

    fn look(&mut self, one: &Item, format: Option<&str>, high: bool) -> usize {
        let font = self.font(&one.look, &one.text);
        let fill = one.fill.or(one.look.behind).filter(|f| *f != 0xff_ffff).map_or(0, |rgb| self.fills.number(format!("<patternFill patternType=\"solid\"><fgColor rgb=\"FF{rgb:06X}\"/><bgColor indexed=\"64\"/></patternFill>")));
        let border = self.border(&one.edges);
        let number = match format {
            None if one.text.is_empty() => 0,
            None => 49,
            Some(f) => own(f).unwrap_or_else(|| 164 + self.formats.number(f.to_owned())),
        };
        let mut align = String::new();
        let across = match one.align { Some(Align::Center) => "center", Some(Align::Right) => "right", _ if format.is_some() && one.align.is_none() => "right", _ => "left" };
        if one.turn != Turn::None {
            // Where such a line begins is up and down here.
            let start = match (one.align, one.turn) { (Some(Align::Center), _) => "center", (Some(Align::Right), Turn::Up) | (_, Turn::Down) => "top", _ => "bottom" };
            let _ = write!(align, " horizontal=\"center\" vertical=\"{start}\" textRotation=\"{}\" wrapText=\"1\"", if one.turn == Turn::Up { 90 } else { 180 });
            return self.looks.number(format!("<xf numFmtId=\"{number}\" fontId=\"{font}\" fillId=\"{fill}\" borderId=\"{border}\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment{align}/></xf>"));
        }
        let _ = write!(align, " horizontal=\"{across}\"");
        #[allow(clippy::cast_possible_truncation)]
        let steps = (one.inset / 7.0).round() as i64;
        if across == "left" && steps > 0 && one.text.len() < 200 && format.is_none() {
            let _ = write!(align, " indent=\"{}\"", steps.min(15));
        }
        let _ = write!(align, " vertical=\"{}\"", if high { "center" } else { "bottom" });
        if one.lines > 1 {
            align.push_str(" wrapText=\"1\"");
        }
        self.looks.number(format!("<xf numFmtId=\"{number}\" fontId=\"{font}\" fillId=\"{fill}\" borderId=\"{border}\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment{align}/></xf>"))
    }

    fn place(&mut self, why: Why, one: &Item) {
        let page = self.read.pages[one.page];
        match self.places.iter_mut().find(|p| p.why == why && p.page == page) {
            Some(p) => p.area = crate::office::page::joined(p.area, one.area),
            None => self.places.push(Place { why, page, last: page, area: one.area }),
        }
    }

    /// The numbers and dates of a table, by row and item.
    fn values(&mut self, grid: &Grid) -> HashMap<(usize, usize), Figure> {
        let mut out = HashMap::new();
        let top = heads(grid);
        for c in 0..grid.wide.len() {
            let held: Vec<(usize, usize, &Item)> = grid.rows.iter().enumerate().skip(top).flat_map(|(r, row)| row.items.iter().enumerate().map(move |(i, one)| (r, i, one)))
                .filter(|(_, _, one)| one.column == c && !one.text.is_empty()).collect();
            let order = figures::order(held.iter().map(|h| h.2.text.as_str()));
            // One time alone may be a share or a verse.
            let hours = held.iter().filter(|h| figures::time(&h.2.text).is_some()).count() > 2;
            for (r, i, one) in held {
                if hours && one.marks.is_empty() && let Some(t) = figures::time(&one.text) {
                    out.insert((r, i), t);
                    continue;
                }
                if one.marks.is_empty() && let Some(d) = figures::date(&one.text, order) {
                    out.insert((r, i), d);
                    continue;
                }
                match figures::read(&one.text, &one.marks, self.habit) {
                    figures::Read::Figure(f) => {
                        if own(&f.format).is_none() && !self.formats.at.contains_key(&f.format) {
                            if self.formats.all.len() >= FORMATS {
                                continue;
                            }
                            self.formats.number(f.format.clone());
                        }
                        out.insert((r, i), f);
                    }
                    figures::Read::Unsure => self.place(Why::Figures, one),
                    figures::Read::Text => {}
                }
            }
        }
        out
    }

    #[allow(clippy::too_many_lines)] // one pass over the rows
    fn sheet(&mut self, grid: &Grid) -> String {
        let values = self.values(grid);
        let top = heads(grid);
        let mut wides: Vec<f64> = grid.wide.iter().map(|w| w + 4.0).collect();
        // A number that has no room shows as crosses.
        for (r, row) in grid.rows.iter().enumerate() {
            for (i, one) in row.items.iter().enumerate().filter(|(_, one)| one.across == 1 && one.turn == Turn::None) {
                let least = room(&one.text, &one.look) + 12.0;
                if values.contains_key(&(r, i)) || one.lines < 2 && least < 260.0 && one.column > 0 {
                    wides[one.column] = wides[one.column].max(least);
                }
            }
        }
        // Whether the figures of a column end at one place.
        let ends: Vec<bool> = (0..grid.wide.len()).map(|c| {
            let held: Vec<&Item> = grid.rows.iter().enumerate().flat_map(|(r, row)| row.items.iter().enumerate().map(move |(i, one)| ((r, i), one)))
                .filter(|(at, one)| one.column == c && one.across == 1 && values.contains_key(at)).map(|h| h.1).collect();
            let spread = |f: &dyn Fn(&Item) -> f64| {
                let mut all: Vec<f64> = held.iter().map(|i| f(i)).collect();
                all.sort_by(f64::total_cmp);
                // A few that stand elsewhere do not count.
                if all.is_empty() { 0.0 } else { all[all.len() * 9 / 10] - all[all.len() / 10] }
            };
            let (from, to) = (spread(&|i| i.inset), spread(&|i| i.inset + i.area[2] - i.area[0]));
            let mid = spread(&|i| i.inset + (i.area[2] - i.area[0]) / 2.0);
            to <= mid + 0.5 && (to < from - 0.5 || to <= from + 0.5 && !grid.ruled) || held.iter().all(|i| i.align.is_none())
        }).collect();
        let mut rows = String::new();
        let mut merged: Vec<String> = Vec::new();
        self.links.clear();
        let mut at = 0;
        let mut line = |cells: &str, high: f64, rows: &mut String| {
            at += 1;
            let _ = write!(rows, "<row r=\"{at}\" ht=\"{:.1}\" customHeight=\"1\">{}</row>", high.clamp(8.0, HIGHEST), cells.replace('\u{1}', &at.to_string()));
            at
        };
        let head = |one: &Item, w: &mut Self| {
            let kept = Item { lines: 1, inset: 0.0, align: Some(Align::Left), edges: [None; 4], ..one.clone() };
            let style = w.look(&kept, None, false);
            let text = w.words(&kept);
            (format!("<c r=\"A\u{1}\" s=\"{style}\" t=\"s\"><v>{text}</v></c>"), if kept.text.chars().any(nepali) { 1.8 } else { 1.35 } * one.look.size.max(8.0) + 2.0)
        };
        for one in &grid.title {
            let (cells, high) = head(one, self);
            line(&cells, high, &mut rows);
        }
        if !grid.title.is_empty() {
            line("", 8.0, &mut rows);
        }
        let above = if grid.title.is_empty() { 0 } else { grid.title.len() + 1 };
        for (r, row) in grid.rows.iter().enumerate() {
            let mut cells: Vec<(usize, String)> = Vec::new();
            let mut need = 0.0_f64;
            for (i, one) in row.items.iter().enumerate() {
                let value = values.get(&(r, i));
                let set = Item { align: Some(Align::Right), ..one.clone() };
                let one = if value.is_some() && one.across == 1 && ends[one.column] { &set } else { one };
                let style = self.look(one, value.map(|v| v.format.as_str()), one.down > 1 || one.lines == 1 && row.items.iter().any(|o| o.lines > 1));
                let here = |c: usize| format!("{}\u{1}", letters(c));
                let cell = match value {
                    Some(v) => format!("<c r=\"{}\" s=\"{style}\"><v>{}</v></c>", here(one.column), v.value),
                    None if one.text.is_empty() && one.marks.is_empty() => format!("<c r=\"{}\" s=\"{style}\"/>", here(one.column)),
                    None => {
                        let text = self.words(one);
                        format!("<c r=\"{}\" s=\"{style}\" t=\"s\"><v>{text}</v></c>", here(one.column))
                    }
                };
                cells.push((one.column, cell));
                if let Some(to) = one.look.link.as_ref().filter(|l| ["https://", "http://", "mailto:"].iter().any(|s| l.starts_with(s))) {
                    self.links.push((format!("{}{}", letters(one.column), above + r + 1), to.clone()));
                }
                for c in one.column + 1..one.column + one.across {
                    cells.push((c, format!("<c r=\"{}\" s=\"{style}\"/>", here(c))));
                }
                if one.across > 1 || one.down > 1 {
                    let first = above + r + 1;
                    merged.push(format!("<mergeCell ref=\"{}{first}:{}{}\"/>", letters(one.column), letters(one.column + one.across - 1), first + one.down - 1));
                }
                if one.down == 1 {
                    let line = if one.text.chars().any(nepali) { 1.75 } else { 1.22 };
                    need = need.max(one.lines.max(1) as f64 * line * one.look.size + 3.0);
                }
            }
            // The rest of a cell that goes on below has its edges too.
            for (q, over) in grid.rows.iter().enumerate().take(r) {
                for one in over.items.iter().filter(|o| q + o.down > r) {
                    let style = self.look(&Item { text: String::new(), marks: String::new(), ..one.clone() }, None, false);
                    cells.extend((one.column..one.column + one.across).map(|c| (c, format!("<c r=\"{}\u{1}\" s=\"{style}\"/>", letters(c)))));
                }
            }
            cells.sort_by_key(|c| c.0);
            cells.dedup_by_key(|c| c.0);
            let cells: String = cells.into_iter().map(|c| c.1).collect();
            line(&cells, need.max(row.high.min(need.max(12.0) * 2.5)), &mut rows);
        }
        if !grid.notes.is_empty() {
            line("", 8.0, &mut rows);
        }
        for one in &grid.notes {
            let (cells, high) = head(one, self);
            line(&cells, high, &mut rows);
        }
        let mut out = format!("{HEAD}<worksheet xmlns=\"{MAIN}\" xmlns:r=\"{LINKS}\"><sheetPr><pageSetUpPr fitToPage=\"1\"/></sheetPr>");
        let last = letters(grid.wide.len() - 1);
        let _ = write!(out, "<dimension ref=\"A1:{last}{}\"/>", at.max(1));
        out.push_str("<sheetViews><sheetView workbookViewId=\"0\">");
        let still = above + top;
        // What says what the columns are stays in view, where there is more than a view of rows.
        if top > 0 && still < 12 && grid.rows.len() > 20 {
            let _ = write!(out, "<pane ySplit=\"{still}\" topLeftCell=\"A{}\" activePane=\"bottomLeft\" state=\"frozen\"/><selection pane=\"bottomLeft\"/>", still + 1);
        }
        out.push_str("</sheetView></sheetViews><sheetFormatPr defaultRowHeight=\"13.5\"/><cols>");
        for (i, w) in wides.iter().enumerate() {
            let _ = write!(out, "<col min=\"{0}\" max=\"{0}\" width=\"{1:.2}\" customWidth=\"1\"/>", i + 1, wide(*w));
        }
        let _ = write!(out, "</cols><sheetData>{rows}</sheetData>");
        if !merged.is_empty() {
            let _ = write!(out, "<mergeCells count=\"{}\">{}</mergeCells>", merged.len(), merged.concat());
        }
        if !self.links.is_empty() {
            let all: String = self.links.iter().enumerate().map(|(i, l)| format!("<hyperlink ref=\"{}\" r:id=\"rId{}\"/>", l.0, i + 1)).collect();
            let _ = write!(out, "<hyperlinks>{all}</hyperlinks>");
        }
        out.push_str("<pageMargins left=\"0.5\" right=\"0.5\" top=\"0.6\" bottom=\"0.6\" header=\"0.3\" footer=\"0.3\"/>");
        let broad: f64 = wides.iter().sum();
        let _ = write!(out, "<pageSetup orientation=\"{}\" fitToWidth=\"1\" fitToHeight=\"0\"/>", if broad > 560.0 { "landscape" } else { "portrait" });
        // Figures that stay text on purpose need no green corner.
        let _ = write!(out, "<ignoredErrors><ignoredError sqref=\"A1:{last}{}\" numberStoredAsText=\"1\"/></ignoredErrors></worksheet>", at.max(1));
        out
    }
}

/// How many of the first rows say what stands under them: those the page sets apart, or those without figures.
fn heads(grid: &Grid) -> usize {
    if grid.top > 0 {
        return grid.top;
    }
    let year = |t: &str| t.len() == 4 && t.parse::<u32>().is_ok_and(|y| (1900..=2100).contains(&y));
    let plain = |r: &crate::office::grid::Row| {
        let held: Vec<&Item> = r.items.iter().filter(|i| !i.text.is_empty()).collect();
        !held.iter().any(|i| figure(&i.text) && !year(&i.text))
    };
    let count = grid.rows.iter().take_while(|r| plain(r)).count();
    // Rows with words alone all the way down say nothing about each other.
    if count > 4 || count >= grid.rows.len() { usize::from(grid.rows.len() > 2 && grid.rows[0].items.iter().all(|i| i.look.bold || i.text.is_empty())) } else { count }
}

/// Names that Excel takes for sheets, each another one: from the titles, or the page.
fn names(grids: &[Grid], read: &Read) -> Vec<String> {
    let clean = |t: &str| -> Vec<String> {
        let t: String = t.chars().map(|c| if matches!(c, '[' | ']' | ':' | '*' | '?' | '/' | '\\') { ' ' } else { c }).collect();
        t.split_whitespace().map(str::to_owned).collect()
    };
    let size = |l: &Look| (l.size * 2.0 + if l.bold { 1.0 } else { 0.0 }).round();
    let full: Vec<Vec<String>> = grids.iter().map(|g| {
        let title = g.title.iter().rev().filter(|t| t.text.chars().filter(|c| c.is_alphabetic()).count() > 3 && !t.text.contains("...")).max_by(|a, b| size(&a.look).total_cmp(&size(&b.look)));
        title.map(|t| clean(&t.text)).unwrap_or_default()
    }).collect();
    // As many whole words as there is room for.
    let short = |words: &[String], room: usize| -> String {
        let mut out = String::new();
        for w in words {
            if out.chars().count() + w.chars().count() + usize::from(!out.is_empty()) > room {
                break;
            }
            if !out.is_empty() { out.push(' '); }
            out.push_str(w);
        }
        if out.is_empty() { words.concat().chars().take(room).collect() } else { out }.trim_matches(['\'', ',', '-', '(', ' ']).to_owned()
    };
    let mut taken: Vec<String> = Vec::new();
    for (i, words) in full.iter().enumerate() {
        let first = short(words, 31);
        // Titles that begin alike are told by what comes after.
        let alike = full.iter().enumerate().filter(|(j, o)| *j != i && *o != words && !first.is_empty() && short(o, 31) == first).map(|(_, o)| o.iter().zip(words).take_while(|(a, b)| a == b).count()).max();
        let mut name = match alike {
            Some(n) if n < words.len() => {
                let from = if n > 0 && words[n..].concat().chars().count() < 4 { n - 1 } else { n };
                short(&words[from..], 31)
            }
            _ => first,
        };
        if name.is_empty() {
            name = format!("Page {}", read.pages[grids[i].page] + 1);
        }
        let base = name.clone();
        let mut n = 2;
        while taken.iter().any(|t| t.to_lowercase() == name.to_lowercase()) {
            let cut: String = base.chars().take(25).collect();
            name = format!("{} ({n})", cut.trim());
            n += 1;
        }
        taken.push(name);
    }
    taken
}

/// Writes the tables; none when there are no tables.
#[must_use]
pub fn write(read: &Read) -> Option<Made> {
    let grids = grids(read);
    if grids.is_empty() {
        return None;
    }
    let all = grids.iter().flat_map(|g| &g.rows).flat_map(|r| &r.items).map(|i| i.text.as_str());
    let base = format!("<sz val=\"{}\"/><color rgb=\"FF000000\"/><name val=\"Arial\"/>", 10);
    let mut w = Writer {
        read,
        habit: figures::habit(all),
        texts: Kept::new(&[]),
        formats: Kept::new(&[]),
        fonts: Kept::new(&[&base]),
        fills: Kept::new(&["<patternFill patternType=\"none\"/>", "<patternFill patternType=\"gray125\"/>"]),
        borders: Kept::new(&["<left/><right/><top/><bottom/><diagonal/>"]),
        looks: Kept::new(&["<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"]),
        places: read.places().into_iter().filter_map(|p| match p.why {
            Why::Scan => Some(p),
            Why::Letters => Some(Place { why: Why::Lost, ..p }),
            _ => None,
        }).collect(),
        links: Vec::new(),
    };
    let mut zip = Zip::default();
    let names = names(&grids, read);
    let mut kinds = String::new();
    let mut links = String::new();
    let mut list = String::new();
    for (i, grid) in grids.iter().enumerate() {
        for (page, area) in &grid.guessed {
            w.place(Why::Columns, &Item { page: *page, area: *area, ..Item::default() });
        }
        let data = w.sheet(grid);
        zip.add(&format!("xl/worksheets/sheet{}.xml", i + 1), data.as_bytes());
        let n = i + 1;
        if !w.links.is_empty() {
            let all: String = w.links.iter().enumerate().map(|(k, l)| format!("<Relationship Id=\"rId{}\" Type=\"{LINKS}/hyperlink\" Target=\"{}\" TargetMode=\"External\"/>", k + 1, told(&l.1))).collect();
            zip.add(&format!("xl/worksheets/_rels/sheet{n}.xml.rels"), format!("{HEAD}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">{all}</Relationships>").as_bytes());
        }
        let _ = write!(kinds, "<Override PartName=\"/xl/worksheets/sheet{n}.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>");
        let _ = write!(links, "<Relationship Id=\"rId{n}\" Type=\"{LINKS}/worksheet\" Target=\"worksheets/sheet{n}.xml\"/>");
        let _ = write!(list, "<sheet name=\"{}\" sheetId=\"{n}\" r:id=\"rId{n}\"/>", told(&names[i]));
    }
    let n = grids.len();
    let mut styles = format!("{HEAD}<styleSheet xmlns=\"{MAIN}\">");
    let formats: String = w.formats.all.iter().enumerate().map(|(i, f)| format!("<numFmt numFmtId=\"{}\" formatCode=\"{}\"/>", 164 + i, told(f))).collect();
    if !formats.is_empty() {
        let _ = write!(styles, "<numFmts count=\"{}\">{formats}</numFmts>", w.formats.all.len());
    }
    let wrap = |all: &[String], many: &str, one: &str| format!("<{many} count=\"{}\">{}</{many}>", all.len(), all.iter().map(|a| format!("<{one}>{a}</{one}>")).collect::<String>());
    styles.push_str(&wrap(&w.fonts.all, "fonts", "font"));
    styles.push_str(&wrap(&w.fills.all, "fills", "fill"));
    styles.push_str(&wrap(&w.borders.all, "borders", "border"));
    styles.push_str("<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>");
    let _ = write!(styles, "<cellXfs count=\"{}\">{}</cellXfs><cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>", w.looks.all.len(), w.looks.all.concat());
    let texts: String = w.texts.all.iter().map(|t| format!("<si>{t}</si>")).collect();
    zip.add("xl/sharedStrings.xml", format!("{HEAD}<sst xmlns=\"{MAIN}\" uniqueCount=\"{}\">{texts}</sst>", w.texts.all.len()).as_bytes());
    zip.add("xl/styles.xml", styles.as_bytes());
    zip.add("xl/workbook.xml", format!("{HEAD}<workbook xmlns=\"{MAIN}\" xmlns:r=\"{LINKS}\"><bookViews><workbookView/></bookViews><sheets>{list}</sheets></workbook>").as_bytes());
    zip.add("xl/_rels/workbook.xml.rels", format!("{HEAD}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">{links}<Relationship Id=\"rId{}\" Type=\"{LINKS}/styles\" Target=\"styles.xml\"/><Relationship Id=\"rId{}\" Type=\"{LINKS}/sharedStrings\" Target=\"sharedStrings.xml\"/></Relationships>", n + 1, n + 2).as_bytes());
    zip.add("_rels/.rels", format!("{HEAD}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"{LINKS}/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>").as_bytes());
    zip.add("[Content_Types].xml", format!("{HEAD}<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>{kinds}<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/><Override PartName=\"/xl/sharedStrings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml\"/></Types>").as_bytes());
    let mut places = w.places;
    places.sort_by(|a, b| a.page.cmp(&b.page).then(a.area[1].total_cmp(&b.area[1])));
    Some(Made { bytes: zip.finish(), sheets: n, places })
}
