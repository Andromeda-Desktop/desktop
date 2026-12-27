//! Fonts in Adobe's Compact Font Format with some of their glyphs.

use std::collections::{BTreeMap, BTreeSet};

/// Strings every reader knows.
const KNOWN: usize = 391;
const CHARSET: u16 = 15;
const ENCODING: u16 = 16;
const SHAPES: u16 = 17;
const PRIVATE: u16 = 18;
const SUBRS: u16 = 19;
const KIND: u16 = 0xc06;
const ROS: u16 = 0xc1e;
const COUNT: u16 = 0xc22;
const FONTS: u16 = 0xc24;
const CHOICE: u16 = 0xc25;
/// Operators whose values are strings.
const TEXTS: [u16; 9] = [0, 1, 2, 3, 4, 0xc15, 0xc16, ROS, 0xc26];
/// Numbers of the font in its maker's lists.
const IDS: [u16; 2] = [13, 14];

/// Operators with their values, each as it was written.
type Table = Vec<(u16, Vec<Vec<u8>>)>;

struct Index<'a> {
    items: Vec<&'a [u8]>,
    end: usize,
}

fn index(data: &[u8], at: usize) -> Option<Index<'_>> {
    let count = usize::from(u16::from_be_bytes(data.get(at..at + 2)?.try_into().ok()?));
    if count == 0 {
        return Some(Index { items: Vec::new(), end: at + 2 });
    }
    let size = usize::from(*data.get(at + 2)?);
    if !(1..=4).contains(&size) {
        return None;
    }
    let start = at + 3 + (count + 1) * size - 1;
    let offset = |i: usize| Some(data.get(at + 3 + i * size..at + 3 + (i + 1) * size)?.iter().fold(0, |n, b| n << 8 | usize::from(*b)));
    let mut items = Vec::with_capacity(count);
    for i in 0..count {
        items.push(data.get(start.checked_add(offset(i)?)?..start.checked_add(offset(i + 1)?)?)?);
    }
    Some(Index { items, end: start + offset(count)? })
}

fn put_index(out: &mut Vec<u8>, items: &[&[u8]]) {
    out.extend_from_slice(&u16::try_from(items.len()).unwrap_or(0).to_be_bytes());
    if items.is_empty() {
        return;
    }
    out.push(4);
    let mut at = 1u32;
    out.extend_from_slice(&at.to_be_bytes());
    for item in items {
        at += u32::try_from(item.len()).unwrap_or(0);
        out.extend_from_slice(&at.to_be_bytes());
    }
    items.iter().for_each(|i| out.extend_from_slice(i));
}

fn table(data: &[u8]) -> Option<Table> {
    let mut out = Table::new();
    let mut held = Vec::new();
    let mut at = 0;
    while let Some(&b) = data.get(at) {
        let long = match b {
            0..=21 => {
                at += 1;
                let mut op = u16::from(b);
                if b == 12 {
                    op = 0xc00 | u16::from(*data.get(at)?);
                    at += 1;
                }
                out.push((op, std::mem::take(&mut held)));
                continue;
            }
            28 => 3,
            29 => 5,
            30 => 2 + data[at + 1..].iter().position(|b| b & 15 == 15 || b >> 4 == 15)?,
            32..=246 => 1,
            247..=254 => 2,
            _ => return None,
        };
        held.push(data.get(at..at + long)?.to_vec());
        at += long;
    }
    Some(out)
}

fn number(v: &[u8]) -> Option<usize> {
    let v = match *v {
        [b @ 32..=246] => i32::from(b) - 139,
        [b @ 247..=250, c] => (i32::from(b) - 247) * 256 + i32::from(c) + 108,
        [b @ 251..=254, c] => -(i32::from(b) - 251) * 256 - i32::from(c) - 108,
        [28, b, c] => i32::from(i16::from_be_bytes([b, c])),
        [29, a, b, c, d] => i32::from_be_bytes([a, b, c, d]),
        _ => return None,
    };
    usize::try_from(v).ok()
}

/// As many bytes for any number, so that places can be filled in once they are known.
fn long(v: usize) -> Vec<u8> {
    [&[29][..], &i32::try_from(v).unwrap_or(0).to_be_bytes()].concat()
}

fn get(table: &Table, op: u16) -> Option<&Vec<Vec<u8>>> {
    table.iter().find(|(o, _)| *o == op).map(|(_, v)| v)
}

fn first(table: &Table, op: u16) -> Option<usize> {
    number(get(table, op)?.first()?)
}

fn set(table: &mut Table, op: u16, values: Vec<Vec<u8>>) {
    if let Some(one) = table.iter_mut().find(|(o, _)| *o == op) {
        one.1 = values;
    } else {
        table.push((op, values));
    }
}

fn written(table: &Table) -> Vec<u8> {
    let mut out = Vec::new();
    for (op, values) in table {
        values.iter().for_each(|v| out.extend_from_slice(v));
        if *op >= 0xc00 {
            out.push(12);
        }
        out.push(op.to_be_bytes()[1]);
    }
    out
}

/// A glyph that is a letter and an accent names both by their usual codes, as the last values before its one operator:
/// the strings that are their names.
fn joined(shape: &[u8]) -> Option<[usize; 2]> {
    let mut at = 0;
    let mut values: Vec<&[u8]> = Vec::new();
    while let Some(&b) = shape.get(at) {
        let long = match b {
            14 => return if let [.., _, _, a, b] = values.as_slice() { Some([known(number(a)?)?, known(number(b)?)?]) } else { None },
            28 => 3,
            32..=246 => 1,
            247..=254 => 2,
            255 => 5,
            _ => return None,
        };
        values.push(shape.get(at..at + long)?);
        at += long;
    }
    None
}

/// The string that names the glyph of a code in Adobe's standard order.
fn known(code: usize) -> Option<usize> {
    const REST: [(usize, usize, usize); 14] = [
        (161, 175, 96), (177, 180, 111), (182, 189, 115), (191, 191, 123), (193, 200, 124), (202, 203, 132), (205, 208, 134), (225, 225, 138), (227, 227, 139),
        (232, 235, 140), (241, 241, 144), (245, 245, 145), (248, 251, 146), (32, 126, 1),
    ];
    REST.iter().find(|(from, to, _)| (*from..=*to).contains(&code)).map(|(from, _, first)| first + code - from)
}

/// What hints and pieces a font has for its glyphs, with the pieces right behind the hints.
fn private(data: &[u8], holder: &Table) -> Option<(Vec<u8>, usize)> {
    let Some(place) = get(holder, PRIVATE) else { return Some((Vec::new(), 0)) };
    let (size, at) = (number(place.first()?)?, number(place.get(1)?)?);
    let mut own = table(data.get(at..at.checked_add(size)?)?)?;
    let pieces = first(&own, SUBRS).map(|from| index(data, at + from)).map_or(Some(None), |i| i.map(Some))?;
    if pieces.is_some() {
        set(&mut own, SUBRS, vec![long(0)]);
        let size = written(&own).len();
        set(&mut own, SUBRS, vec![long(size)]);
    }
    let mut out = written(&own);
    let size = out.len();
    if let Some(pieces) = pieces {
        put_index(&mut out, &pieces.items);
    }
    Some((out, size))
}

/// Which of the fonts within it each glyph is of.
fn choice(data: &[u8], at: usize, glyph: usize) -> Option<u8> {
    let two = |at: usize| Some(usize::from(u16::from_be_bytes(data.get(at..at + 2)?.try_into().ok()?)));
    match data.get(at)? {
        0 => data.get(at + 1 + glyph).copied(),
        3 => (0..two(at + 1)?).map(|i| at + 3 + i * 3).take_while(|r| two(*r).is_some_and(|f| f <= glyph)).last().and_then(|r| data.get(r + 2).copied()),
        _ => None,
    }
}

/// The glyph of each number that a font of many letters gives them.
fn cids(data: &[u8], at: usize, glyphs: usize) -> Option<BTreeMap<usize, usize>> {
    let two = |at: usize| Some(usize::from(u16::from_be_bytes(data.get(at..at + 2)?.try_into().ok()?)));
    let mut out = BTreeMap::from([(0, 0)]);
    let mut glyph = 1;
    let kind = *data.get(at)?;
    let mut at = at + 1;
    while glyph < glyphs {
        let from = two(at)?;
        let (left, step) = match kind {
            0 => (0, 2),
            1 => (usize::from(*data.get(at + 2)?), 3),
            2 => (two(at + 2)?, 4),
            _ => return None,
        };
        for i in 0..=left {
            out.entry(from + i).or_insert(glyph);
            glyph += 1;
        }
        at += step;
    }
    Some(out)
}

pub(super) fn count(data: &[u8]) -> Option<usize> {
    let names = index(data, usize::from(*data.get(2)?))?;
    let tops = index(data, names.end)?;
    Some(index(data, first(&table(tops.items.first()?)?, SHAPES)?)?.items.len())
}

/// The font with these glyphs from 1 on. `many`: it is one of many letters, and has them by its own numbers for them, if
/// it has such.
pub(super) fn again(data: &[u8], glyphs: &[u32], many: bool) -> Option<Vec<u8>> {
    let names = index(data, usize::from(*data.get(2)?))?;
    let tops = index(data, names.end)?;
    let strings = index(data, tops.end)?;
    let pieces = index(data, strings.end)?;
    let mut top = table(tops.items.first()?)?;
    if first(&top, KIND).is_some_and(|k| k != 2) {
        return None;
    }
    let shapes = index(data, first(&top, SHAPES)?)?.items;
    let of_many = get(&top, ROS).is_some();
    let numbers = if of_many && many { Some(cids(data, first(&top, CHARSET)?, shapes.len())?) } else { None };
    let mut olds: Vec<usize> =
        std::iter::once(0).chain(glyphs.iter().map(|g| numbers.as_ref().map_or(*g as usize, |n| n.get(&(*g as usize)).copied().unwrap_or(0)))).collect();
    // What some of them are made of keeps its name.
    let mut pieces_of: Vec<usize> = Vec::new();
    let made: BTreeSet<usize> = olds.iter().filter_map(|g| joined(shapes.get(*g)?)).flatten().collect();
    if !made.is_empty() {
        if of_many {
            return None;
        }
        let strings = match first(&top, CHARSET).unwrap_or(0) {
            0 => (0..229).map(|i| (i, i)).collect(),
            at => cids(data, at, shapes.len())?,
        };
        for name in made {
            olds.push(*strings.get(&name)?);
            pieces_of.push(name);
        }
    }
    let kept: Vec<&[u8]> = olds.iter().map(|g| shapes.get(*g).copied()).collect::<Option<_>>()?;

    let mut words: Vec<Vec<u8>> = Vec::new();
    let mut word = |text: Vec<u8>| {
        words.push(text);
        KNOWN + words.len() - 1
    };
    let mut texts = |t: &mut Table| {
        t.retain(|(op, _)| !IDS.contains(op));
        for (_, values) in t.iter_mut().filter(|(op, _)| TEXTS.contains(op)) {
            let some = if values.len() == 3 { 2 } else { 1 };
            for v in values.iter_mut().take(some) {
                if let Some(text) = number(v).and_then(|n| n.checked_sub(KNOWN)).and_then(|n| strings.items.get(n)) {
                    *v = long(word(text.to_vec()));
                }
            }
        }
    };
    texts(&mut top);
    let mut fonts: Vec<(Table, Vec<u8>, usize)> = Vec::new();
    let mut choices = Vec::new();
    if of_many {
        for font in index(data, first(&top, FONTS)?)?.items {
            let mut font = table(font)?;
            texts(&mut font);
            let (own, size) = private(data, &font)?;
            fonts.push((font, own, size));
        }
        let from = first(&top, CHOICE)?;
        choices.push(0);
        choices.extend(olds.iter().map(|g| choice(data, from, *g)).collect::<Option<Vec<u8>>>()?);
    }
    let mut charset = Vec::new();
    if of_many {
        if olds.len() > 1 {
            charset.extend_from_slice(&[2, 0, 1]);
            charset.extend_from_slice(&u16::try_from(olds.len() - 2).ok()?.to_be_bytes());
        } else {
            charset.push(0);
        }
        set(&mut top, COUNT, vec![long(olds.len())]);
    } else {
        charset.push(0);
        for i in 1..=glyphs.len() {
            charset.extend_from_slice(&u16::try_from(word(format!("g{i}").into_bytes())).ok()?.to_be_bytes());
        }
        for name in pieces_of {
            charset.extend_from_slice(&u16::try_from(name).ok()?.to_be_bytes());
        }
    }
    let own = if of_many { None } else { Some(private(data, &top)?) };
    top.retain(|(op, _)| *op != ENCODING);
    // The order a font of many letters says what it is in comes first.
    top.sort_by_key(|(op, _)| *op != ROS);

    let lay = |top: &mut Table, fonts: &mut Vec<(Table, Vec<u8>, usize)>| {
        let mut out = vec![1, 0, 4, 4];
        put_index(&mut out, &names.items[..1.min(names.items.len())]);
        put_index(&mut out, &[&written(top)]);
        put_index(&mut out, &words.iter().map(Vec::as_slice).collect::<Vec<_>>());
        put_index(&mut out, &pieces.items);
        set(top, CHARSET, vec![long(out.len())]);
        out.extend_from_slice(&charset);
        if of_many {
            set(top, CHOICE, vec![long(out.len())]);
            out.extend_from_slice(&choices);
        }
        set(top, SHAPES, vec![long(out.len())]);
        put_index(&mut out, &kept);
        if let Some((own, size)) = &own {
            set(top, PRIVATE, vec![long(*size), long(out.len())]);
            out.extend_from_slice(own);
        }
        for (font, own, size) in fonts.iter_mut() {
            set(font, PRIVATE, vec![long(*size), long(out.len())]);
            out.extend_from_slice(own);
        }
        if of_many {
            set(top, FONTS, vec![long(out.len())]);
            let all: Vec<Vec<u8>> = fonts.iter().map(|f| written(&f.0)).collect();
            put_index(&mut out, &all.iter().map(Vec::as_slice).collect::<Vec<_>>());
        }
        out
    };
    // Once for how long it all is, once for where it then is, and once to write that down.
    for _ in 0..2 {
        lay(&mut top, &mut fonts);
    }
    Some(lay(&mut top, &mut fonts))
}
