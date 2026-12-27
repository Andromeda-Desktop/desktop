//! What stands at the top and the foot of page after page: in a Word file that is one head and one foot, and the number
//! in it counts by itself.

use crate::doc::Doc;
use crate::edit::layout::Layout;
use crate::edit::trace::common;
use crate::office::page::{Para, Piece, Sheet, Area, cross, joined, within};
use std::collections::HashMap;

/// How far from a page's edge its head and foot are looked for, as a part of its height.
const ZONE: f64 = 0.16;
/// Two pages have the same thing at a place this near.
const NEAR: f64 = 2.5;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum What {
    Words,
    Picture,
    Shape,
}

#[derive(Clone, Debug)]
struct Item {
    what: What,
    area: Area,
    size: f64,
    /// Its words, each number as "#".
    text: String,
    /// How many parts its widest line has, with wide places between them.
    parts: usize,
    /// What each of its numbers is.
    values: Vec<i64>,
    at_top: bool,
    /// Nothing of the page's words is further out.
    outmost: bool,
}

/// One page, looked at only as far as its head and foot need it.
pub struct Glance {
    items: Vec<Item>,
    size: (f64, f64),
    /// Where the words above the last strip of the page end.
    lowest: Option<f64>,
}

/// The words with "#" for each number, so that page 7 reads like page 8.
fn told(text: &str) -> String {
    let mut out = String::new();
    let mut digits = false;
    for c in text.chars() {
        if c.is_numeric() {
            if !digits {
                out.push('#');
            }
            digits = true;
        } else {
            digits = false;
            out.push(c);
        }
    }
    // A number told in Roman letters, alone.
    if !out.is_empty() && out.len() < 8 && out.chars().all(|c| "ivxlc".contains(c.to_ascii_lowercase())) { "#".into() } else { out }
}

/// The numbers in the words, one for each "#".
fn values(text: &str) -> Vec<i64> {
    let digit = |c: char| c.to_digit(10).or_else(|| ('०'..='९').contains(&c).then(|| u32::from(c) - 0x966)).unwrap_or(0);
    let whole = |part: &str| part.chars().fold(0_i64, |n, c| n.saturating_mul(10).saturating_add(i64::from(digit(c))));
    text.split(|c: char| !c.is_numeric()).filter(|p| !p.is_empty()).map(whole).collect()
}

/// Whether the numbers stay, or go up with the pages. Others are figures of the page itself, as in the rows of a table
/// that begins at one height on page after page. `held` are pages with what their numbers are.
fn counts(held: &[(usize, &[i64])]) -> bool {
    let longest = held.iter().map(|h| h.1.len()).max().unwrap_or(0);
    (0..longest).all(|n| {
        let steps = held.windows(2).filter_map(|w| Some((i64::try_from(w[1].0 - w[0].0).ok()?, w[1].1.get(n)? - w[0].1.get(n)?)));
        // Two pages on a sheet go up by two, and each part of a document may begin with one.
        let (good, all) = steps.fold((0, 0), |(good, all), (pages, up)| (good + usize::from(up == 0 || up == pages || up == 2 * pages), all + 1));
        good * 2 >= all
    })
}

#[must_use]
pub fn glance(doc: &Doc, page: &crate::doc::Page) -> Glance {
    let layout: Layout = crate::edit::layout::read(doc, page);
    let size = page.size();
    let (top, foot) = (ZONE * size.1, (1.0 - ZONE) * size.1);
    let mut items: Vec<Item> = Vec::new();
    let add = |items: &mut Vec<Item>, what, area: Area, text: &str, letter: f64| {
        if area[3] < top || area[1] > foot {
            items.push(Item { what, area, size: letter, text: told(text), values: values(text), parts: 1, at_top: area[3] < top, outmost: false });
        }
    };
    let mut highest = f64::MAX;
    let mut lowest = f64::MIN;
    for b in &layout.blocks {
        let a = page.rect_to_shown(b.area());
        highest = highest.min(a[1]);
        lowest = lowest.max(a[3]);
        add(&mut items, What::Words, a, &format!("{}{}", b.sign, b.text()), b.lines[0].size);
        let parts = b.lines.iter().map(|l| 1 + l.words.windows(2).filter(|w| w[1].x0() - w[0].x1() > 1.5 * l.size).count()).max();
        if let Some(i) = items.last_mut().filter(|i| i.area == a) {
            i.parts = parts.unwrap_or(1);
        }
    }
    for d in layout.trace.drawn.iter().filter(|d| d.picture) {
        add(&mut items, What::Picture, page.rect_to_shown(common(d.area, d.clip)), "", 0.0);
    }
    for s in layout.trace.shapes.iter().filter(|s| s.fill.is_some_and(|f| f != 0xff_ffff) || s.stroke.is_some()).take(400) {
        add(&mut items, What::Shape, page.rect_to_shown(common(s.area, s.clip)), "", 0.0);
    }
    for i in &mut items {
        i.outmost = i.what == What::Words && if i.at_top { i.area[1] < highest + 0.5 * i.size } else { i.area[3] > lowest - 0.5 * i.size };
    }
    let above = layout.blocks.iter().map(|b| page.rect_to_shown(b.area())).filter(|a| a[1] <= 0.91 * size.1).map(|a| a[3]).max_by(f64::total_cmp);
    Glance { items, size, lowest: above }
}

/// The places of each page that belong to its head or foot.
#[derive(Clone, Debug, Default)]
pub struct Heads {
    pub top: Vec<Area>,
    pub foot: Vec<Area>,
    /// Where the pages around it have their number, when its own stands so close to the text that it looks like a part.
    pub number: Option<Area>,
}

impl Heads {
    #[must_use]
    pub fn at_top(&self, a: &Area) -> bool {
        self.top.iter().any(|h| within(a, h) > 0.9)
    }

    #[must_use]
    pub fn at_foot(&self, a: &Area) -> bool {
        self.foot.iter().any(|h| within(a, h) > 0.9)
    }
}

fn near(a: &Area, b: &Area) -> bool {
    (a[1] - b[1]).abs() < NEAR && (a[3] - b[3]).abs() < NEAR
}

/// The last line of a page that stands far below everything else: its number, or who it is from.
fn lonely(page: &Glance) -> Vec<Area> {
    let low = 0.91 * page.size.1;
    let foot = |i: &&Item| i.what == What::Words && !i.at_top && i.area[1] > low;
    let mut all: Vec<&Item> = page.items.iter().filter(foot).collect();
    all.sort_by(|a, b| a.area[1].total_cmp(&b.area[1]));
    // All that is down there, or only the last of it.
    while let Some(first) = all.first() {
        let (top, size) = (first.area[1], all.iter().map(|i| i.size).fold(0.0, f64::max));
        let above = |a: &Area| a[3] > top - 1.8 * size && a[1] < top - 1.0;
        let near = page.lowest.is_some_and(|l| l < low && top - l < 1.8 * size)
            || page.items.iter().any(|i| i.what == What::Words && above(&i.area))
            || page.items.iter().any(|i| i.what != What::Words && i.area[3] > top - 2.0 * size && i.area[1] < top - 2.0 * size);
        if !near && all.iter().map(|i| i.area[3]).fold(0.0, f64::max) - top <= 3.5 * size {
            break;
        }
        all.remove(0);
    }
    all.iter().map(|i| [i.area[0] - 1.0, i.area[1] - 1.0, i.area[2] + 1.0, i.area[3] + 1.0]).collect()
}

/// Finds what the pages share at their tops and feet.
#[must_use]
pub fn heads(pages: &[Glance]) -> Vec<Heads> {
    let mut out = vec![Heads::default(); pages.len()];
    if let [page] = pages {
        out[0].foot = lonely(page);
    }
    if pages.len() < 2 {
        return out;
    }
    let mut same: HashMap<(What, String, bool), Vec<(usize, usize)>> = HashMap::new();
    for (p, page) in pages.iter().enumerate() {
        for (i, item) in page.items.iter().enumerate() {
            same.entry((item.what, item.text.clone(), item.at_top)).or_default().push((p, i));
        }
    }
    let mut mine: Vec<Vec<usize>> = vec![Vec::new(); pages.len()];
    for held in same.values() {
        let mut left = held.clone();
        while let Some(&(p, i)) = left.first() {
            let first = &pages[p].items[i];
            // Words may begin elsewhere on the other side of a sheet; what is drawn has to lie in one place.
            let (like, other): (Vec<_>, Vec<_>) = left.iter().partition(|(q, j)| {
                let o = &pages[*q].items[*j];
                near(&o.area, &first.area) && pages[*q].size == pages[p].size && (first.what == What::Words || (o.area[0] - first.area[0]).abs() < NEAR && (o.area[2] - first.area[2]).abs() < NEAR)
            });
            let mut on: Vec<usize> = like.iter().map(|l: &&(usize, usize)| l.0).collect();
            on.dedup();
            let enough = if pages.len() == 2 { 2 } else { (pages.len() / 4).clamp(2, 12) };
            let next = on.windows(2).any(|w| w[1] - w[0] <= 2);
            // A page of the same form, filled in twice, has more in common than its head.
            let numbers: Vec<(usize, &[i64])> = like.iter().map(|(q, j)| (*q, pages[*q].items[*j].values.as_slice())).collect();
            if on.len() >= enough && next && counts(&numbers) && (first.what != What::Words || first.text.len() > 1 || first.text == "#") {
                for (q, j) in &like {
                    mine[*q].push(*j);
                }
            }
            left = other.into_iter().copied().collect();
        }
    }
    // A head that tells the chapter: always there, at one height, with other words from time to time.
    for top in [true, false] {
        let rows: Vec<(usize, usize)> = pages.iter().enumerate().flat_map(|(p, g)| g.items.iter().enumerate().filter(move |(_, i)| i.outmost && i.at_top == top).map(move |(i, _)| (p, i))).collect();
        for &(p, i) in &rows {
            if mine[p].contains(&i) {
                continue;
            }
            let own = &pages[p].items[i];
            let like = rows.iter().filter(|(q, j)| mine[*q].contains(j) && near(&pages[*q].items[*j].area, &own.area) && (pages[*q].items[*j].size - own.size).abs() < 0.3).count();
            if own.text.len() < 120 && like * 2 > pages.len() {
                mine[p].push(i);
            }
        }
    }
    for (p, held) in mine.iter().enumerate() {
        let page = &pages[p];
        for top in [true, false] {
            // Four parts or more beside each other are the first row of a table, which a table keeps on every page.
            let row = |i: &Item| page.items.iter().filter(|o| o.what == What::Words && o.at_top == i.at_top && o.area[1] < i.area[3] - 1.0 && o.area[3] > i.area[1] + 1.0).map(|o| o.parts).sum::<usize>() > 3;
            // From the edge inwards, as far as nothing of the page itself is between.
            let mut own: Vec<&Item> = held.iter().map(|&i| &page.items[i]).filter(|i| i.at_top == top && !(i.what == What::Words && row(i))).collect();
            own.sort_by(|a, b| if top { a.area[1].total_cmp(&b.area[1]) } else { b.area[3].total_cmp(&a.area[3]) });
            let words: Vec<Area> = page.items.iter().enumerate().filter(|(i, o)| o.what == What::Words && o.at_top == top && (!held.contains(i) || row(o))).map(|(_, o)| o.area).collect();
            // Nor is the ground of such a row.
            let table: Vec<Area> = page.items.iter().filter(|o| o.what == What::Words && o.at_top == top && row(o)).map(|o| o.area).collect();
            own.retain(|i| i.what == What::Words || !table.iter().any(|t| within(t, &i.area) > 0.9));
            let mut all: Option<Area> = None;
            let mut areas: Vec<Area> = Vec::new();
            for item in own {
                let whole = all.map_or(item.area, |a| joined(a, item.area));
                let edge = if top { [0.0, 0.0, page.size.0, whole[3] - 1.0] } else { [0.0, whole[1] + 1.0, page.size.0, page.size.1] };
                if words.iter().any(|w| cross(w, &edge) && if top { w[3] < edge[3] + 1.0 } else { w[1] > edge[1] - 1.0 }) && item.what == What::Words {
                    break;
                }
                all = Some(whole);
                let a = item.area;
                areas.push([a[0] - 1.0, a[1] - 1.0, a[2] + 1.0, a[3] + 1.0]);
            }
            if top { out[p].top = areas } else { out[p].foot = areas }
        }
    }
    let place = |p: usize| pages[p].items.iter().find(|i| !i.at_top && i.text == "#" && out[p].at_foot(&i.area)).map(|i| i.area);
    let places: Vec<Option<Area>> = (0..pages.len()).map(place).collect();
    for p in 0..pages.len() {
        if places[p].is_none() {
            let beside = (1..=6).flat_map(|by| [p.checked_sub(by), Some(p + by)]).flatten().filter(|&q| q < pages.len() && pages[q].size == pages[p].size);
            out[p].number = beside.filter_map(|q| places[q]).next().map(|a| [a[0] - 4.0, a[1] - 2.0, a[2] + 4.0, a[3] + 2.0]);
        }
    }
    out
}

/// Stands in a head's or foot's words for the number of the page, and for how many there are.
pub const NUMBER: char = '\u{fffe}';
pub const COUNT: char = '\u{ffff}';

fn paras(pieces: &mut [Piece]) -> Vec<&mut Para> {
    pieces.iter_mut().flat_map(|p| match p {
        Piece::Para(p) => vec![p],
        Piece::Table(t) => t.cells.iter_mut().flat_map(|c| paras(&mut c.pieces)).collect(),
        Piece::Picture(_) => Vec::new(),
    }).collect()
}

/// The numbers in a text: from, to, how much, and whether in Nepali and Hindi digits.
fn numbers(text: &str) -> Vec<(usize, usize, i64, bool)> {
    let digit = |c: char| c.to_digit(10).map(|d| (d, false)).or_else(|| ('०'..='९').contains(&c).then(|| (u32::from(c) - 0x966, true)));
    let mut out: Vec<(usize, usize, i64, bool)> = Vec::new();
    let part = |c: Option<char>| c.is_some_and(|c| c.is_numeric());
    for (i, c) in text.char_indices() {
        let Some((d, far)) = digit(c) else { continue };
        match out.last_mut() {
            Some(n) if n.1 == i && n.3 == far => *n = (n.0, i + c.len_utf8(), n.2.saturating_mul(10).saturating_add(i64::from(d)), far),
            _ => out.push((i, i + c.len_utf8(), i64::from(d), far)),
        }
    }
    // Not the parts of 1.0890 or 12/05.
    let joins = |c: char| matches!(c, '.' | ',' | '/' | ':');
    out.retain(|n| {
        let (mut before, mut after) = (text[..n.0].chars().rev(), text[n.1..].chars());
        !(before.next().is_some_and(joins) && part(before.next()) || after.next().is_some_and(joins) && part(after.next()))
    });
    out
}

/// A number of a head or foot: how much more it is than the page's place in the file, whether its digits are Nepali, and
/// the word before it, as in "Sec 2", unless it stands at an end.
type Seen = (i64, bool, String);

/// The numbers of a paragraph: which run they are in, from, to, how much, and what tells them from others.
fn seen(p: &Para, page: i64) -> Vec<(usize, usize, usize, i64, Seen)> {
    let all: String = p.runs.iter().map(|r| r.text.as_str()).collect();
    let mut start = 0;
    let mut out = Vec::new();
    for (i, r) in p.runs.iter().enumerate() {
        for (a, b, value, far) in numbers(&r.text) {
            let (before, after) = (all[..start + a].trim_end_matches(' '), all[start + b..].trim());
            let word: String = before.chars().rev().take_while(|c| c.is_alphabetic()).collect();
            let word = if after.is_empty() || before.trim().is_empty() || before.ends_with('\t') { String::new() } else { word };
            out.push((i, a, b, value, (value - page, far, word)));
        }
        start += r.text.len();
    }
    out
}

/// Makes the numbers of pages count by themselves where they go up by one from page to page.
pub fn count(sheets: &mut [Sheet]) {
    let all = sheets.len();
    let mut found: Vec<Vec<Seen>> = Vec::with_capacity(all);
    for (n, s) in sheets.iter_mut().enumerate() {
        let n = i64::try_from(n).unwrap_or(0);
        found.push(paras(&mut s.head.pieces).into_iter().chain(paras(&mut s.foot.pieces)).flat_map(|p| seen(p, n)).map(|t| t.4).collect());
    }
    let mut often: HashMap<&Seen, usize> = HashMap::new();
    for f in found.iter().flatten() {
        *often.entry(f).or_default() += 1;
    }
    for (n, s) in sheets.iter_mut().enumerate() {
        let beside = |k: &Seen| n > 0 && found[n - 1].contains(k) || found.get(n + 1).is_some_and(|f| f.contains(k));
        // Nepali digits stay as they are: not every program counts in them.
        let Some(from) = found[n].iter().filter(|k| !k.1 && beside(k)).max_by_key(|k| (often[k], -k.0)).cloned() else { continue };
        let place = i64::try_from(n).unwrap_or(0);
        let own = from.0 + place;
        let mut done = false;
        for para in paras(&mut s.head.pieces).into_iter().chain(paras(&mut s.foot.pieces)) {
            let mut signs: Vec<(usize, usize, usize, char)> = Vec::new();
            for (run, a, b, value, k) in seen(para, place) {
                if !done && k == from {
                    done = true;
                    signs.push((run, a, b, NUMBER));
                } else if done && from.0 == 1 && all > 1 && usize::try_from(value).is_ok_and(|v| v == all) && !k.1 {
                    signs.push((run, a, b, COUNT));
                }
            }
            for (run, a, b, sign) in signs.into_iter().rev() {
                para.runs[run].text.replace_range(a..b, &sign.to_string());
            }
        }
        s.number = Some((own, from.1));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn figures_of_a_table_are_no_page_numbers() {
        let of = |all: &[&str]| {
            let held: Vec<Vec<i64>> = all.iter().map(|t| values(t)).collect();
            counts(&held.iter().enumerate().map(|(p, v)| (p, v.as_slice())).collect::<Vec<_>>())
        };
        assert!(of(&["Page 7 of 12", "Page 8 of 12", "Page 9 of 12"]));
        assert!(of(&["पृष्ठ ९", "पृष्ठ १०", "पृष्ठ ११"]));
        assert!(of(&["98", "99", "1", "2", "3"]));
        assert!(!of(&["1,204.50", "5,000.00"]));
        assert!(!of(&["12", "9", "31", "4"]));
    }

    #[test]
    fn numbers_read_alike() {
        assert_eq!(told("Page 12 of 340"), "Page # of #");
        assert_eq!(told("पृष्ठ १२"), "पृष्ठ #");
        assert_eq!(told("xiv"), "#");
        assert_eq!(told("mix"), "mix");
    }
}
