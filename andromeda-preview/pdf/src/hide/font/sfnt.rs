//! `TrueType` fonts with some of their glyphs.

use std::collections::HashMap;

fn u16_at(d: &[u8], at: usize) -> Option<usize> {
    Some(usize::from(u16::from_be_bytes(d.get(at..at + 2)?.try_into().ok()?)))
}

fn u32_at(d: &[u8], at: usize) -> Option<usize> {
    usize::try_from(u32::from_be_bytes(d.get(at..at + 4)?.try_into().ok()?)).ok()
}

pub(super) fn table<'a>(data: &'a [u8], tag: &[u8; 4]) -> Option<&'a [u8]> {
    let start = if data.get(..4)? == b"ttcf" { u32_at(data, 12)? } else { 0 };
    if !matches!(data.get(start..start + 4)?, b"\0\x01\0\0" | b"true" | b"OTTO") {
        return None;
    }
    let count = u16_at(data, start + 4)?;
    (0..count).map(|i| start + 12 + i * 16).find(|at| data.get(*at..at + 4) == Some(tag)).and_then(|at| {
        let from = u32_at(data, at + 8)?;
        data.get(from..data.len().min(from.checked_add(u32_at(data, at + 12)?)?))
    })
}

/// Where glyphs are, by their number.
struct Shapes<'a> {
    glyf: &'a [u8],
    loca: &'a [u8],
    long: bool,
}

impl<'a> Shapes<'a> {
    fn new(data: &'a [u8]) -> Option<Self> {
        Some(Self { glyf: table(data, b"glyf")?, loca: table(data, b"loca")?, long: u16_at(table(data, b"head")?, 50)? != 0 })
    }

    fn get(&self, glyph: usize) -> &'a [u8] {
        let at = |i: usize| if self.long { u32_at(self.loca, i * 4) } else { u16_at(self.loca, i * 2).map(|v| v * 2) };
        let place = at(glyph).zip(at(glyph + 1));
        // The last one can end nowhere.
        place.and_then(|(from, to)| self.glyf.get(from..if to < from { self.glyf.len() } else { to.min(self.glyf.len()) })).unwrap_or_default()
    }

    fn count(&self) -> usize {
        (self.loca.len() / if self.long { 4 } else { 2 }).saturating_sub(1)
    }
}

pub(super) fn count(data: &[u8]) -> Option<usize> {
    let shapes = Shapes::new(data)?;
    Some((0..shapes.count()).filter(|i| !shapes.get(*i).is_empty()).count())
}

/// Where a glyph that is made of others names them.
fn parts(glyph: &[u8]) -> Vec<usize> {
    let mut out = Vec::new();
    if glyph.first().is_none_or(|b| b & 0x80 == 0) {
        return out;
    }
    let mut at = 10;
    while let Some(flags) = u16_at(glyph, at) {
        out.push(at + 2);
        at += 4 + if flags & 1 != 0 { 4 } else { 2 };
        at += if flags & 8 != 0 { 2 } else if flags & 0x40 != 0 { 4 } else if flags & 0x80 != 0 { 8 } else { 0 };
        if flags & 0x20 == 0 {
            break;
        }
    }
    out.retain(|at| at + 2 <= glyph.len());
    out
}

fn put16(out: &mut Vec<u8>, v: usize) {
    out.extend_from_slice(&u16::try_from(v & 0xffff).unwrap_or(0).to_be_bytes());
}

fn put32(out: &mut Vec<u8>, v: usize) {
    out.extend_from_slice(&u32::try_from(v).unwrap_or(u32::MAX).to_be_bytes());
}

/// A list of codes, each with its glyph, in order.
fn segments(map: &[(u32, u32)]) -> Vec<u8> {
    let mut all: Vec<(usize, usize)> = map.iter().map(|(c, g)| (*c as usize, *g as usize)).collect();
    all.push((0xffff, 0));
    let count = all.len();
    let bits = usize::BITS - 1 - count.leading_zeros();
    let range = 2usize << bits;
    let mut out = Vec::new();
    for v in [4, 16 + count * 8, 0, count * 2, range, bits as usize, count * 2 - range] {
        put16(&mut out, v);
    }
    all.iter().for_each(|(c, _)| put16(&mut out, *c));
    put16(&mut out, 0);
    all.iter().for_each(|(c, _)| put16(&mut out, *c));
    all.iter().for_each(|(c, g)| put16(&mut out, if *c == 0xffff { 1 } else { (g + 0x1_0000 - c) & 0xffff }));
    all.iter().for_each(|_| put16(&mut out, 0));
    out
}

fn codes(map: &[(u32, u32)]) -> Vec<u8> {
    let mut bytes = vec![0; 256];
    for (code, glyph) in map {
        if let (Some(b), Ok(g)) = (bytes.get_mut(*code as usize), u8::try_from(*glyph)) {
            *b = g;
        }
    }
    let far = segments(&map.iter().map(|(c, g)| (0xf000 + c, *g)).collect::<Vec<_>>());
    let mut out = Vec::new();
    for v in [0, 2, 1, 0] {
        put16(&mut out, v);
    }
    put32(&mut out, 20);
    put16(&mut out, 3);
    put16(&mut out, 0);
    put32(&mut out, 20 + 262);
    for v in [0, 262, 0] {
        put16(&mut out, v);
    }
    out.extend(bytes);
    out.extend(far);
    out
}

fn sum(data: &[u8]) -> u32 {
    data.chunks(4).fold(0u32, |sum, c| {
        let mut four = [0; 4];
        four[..c.len()].copy_from_slice(c);
        sum.wrapping_add(u32::from_be_bytes(four))
    })
}

/// The font with these glyphs from 1 on, and those they are made of. `map`: codes and their new glyphs.
pub(super) fn again(data: &[u8], glyphs: &[u32], map: Option<&[(u32, u32)]>) -> Option<Vec<u8>> {
    let shapes = Shapes::new(data)?;
    let mut all: Vec<usize> = std::iter::once(0).chain(glyphs.iter().map(|g| *g as usize)).collect();
    let mut new: HashMap<usize, usize> = HashMap::new();
    for (i, g) in all.iter().enumerate() {
        new.entry(*g).or_insert(i);
    }
    let mut at = 0;
    while at < all.len() {
        let glyph = shapes.get(all[at]);
        for part in parts(glyph).into_iter().filter_map(|p| u16_at(glyph, p)) {
            new.entry(part).or_insert_with(|| {
                all.push(part);
                all.len() - 1
            });
        }
        at += 1;
        if all.len() > 0xffff {
            return None;
        }
    }
    let (hhea, hmtx) = (table(data, b"hhea")?, table(data, b"hmtx")?);
    let wide = u16_at(hhea, 34)?;
    let (mut glyf, mut loca, mut metrics) = (Vec::new(), Vec::new(), Vec::new());
    for &old in &all {
        put32(&mut loca, glyf.len());
        let start = glyf.len();
        let glyph = shapes.get(old);
        glyf.extend_from_slice(glyph);
        for part in parts(glyph) {
            let number = new.get(&u16_at(glyph, part)?).copied()?;
            glyf[start + part..start + part + 2].copy_from_slice(&u16::try_from(number).ok()?.to_be_bytes());
        }
        glyf.resize(glyf.len().next_multiple_of(4), 0);
        let last = wide.saturating_sub(1);
        put16(&mut metrics, u16_at(hmtx, old.min(last) * 4).unwrap_or(0));
        put16(&mut metrics, if old < wide { u16_at(hmtx, old * 4 + 2) } else { u16_at(hmtx, wide * 4 + (old - wide) * 2) }.unwrap_or(0));
    }
    put32(&mut loca, glyf.len());
    let patched = |tag: &[u8; 4], at: usize, v: usize| {
        let mut t = table(data, tag)?.to_vec();
        t.get_mut(at..at + 2)?.copy_from_slice(&u16::try_from(v).ok()?.to_be_bytes());
        Some(t)
    };
    let mut head = patched(b"head", 50, 1)?;
    head.get_mut(8..12)?.fill(0);
    let mut post = table(data, b"post").and_then(|p| p.get(..32)).map_or_else(|| vec![0; 32], <[u8]>::to_vec);
    post[..4].copy_from_slice(&[0, 3, 0, 0]);
    let mut tables: Vec<([u8; 4], Vec<u8>)> = vec![
        (*b"glyf", glyf), (*b"head", head), (*b"hhea", patched(b"hhea", 34, all.len())?), (*b"hmtx", metrics), (*b"loca", loca),
        (*b"maxp", patched(b"maxp", 4, all.len())?), (*b"post", post),
    ];
    for tag in [b"cvt ", b"fpgm", b"prep"] {
        tables.extend(table(data, tag).map(|t| (*tag, t.to_vec())));
    }
    if let Some(map) = map {
        tables.push((*b"cmap", codes(map)));
        tables.extend(table(data, b"OS/2").map(|t| (*b"OS/2", t.to_vec())));
    }
    tables.sort_by_key(|t| t.0);
    let bits = usize::BITS - 1 - tables.len().leading_zeros();
    let mut out = vec![0, 1, 0, 0];
    for v in [tables.len(), 16 << bits, bits as usize, tables.len() * 16 - (16 << bits)] {
        put16(&mut out, v);
    }
    let mut from = 12 + tables.len() * 16;
    for (tag, table) in &tables {
        out.extend_from_slice(tag);
        out.extend_from_slice(&sum(table).to_be_bytes());
        put32(&mut out, from);
        put32(&mut out, table.len());
        from += table.len().next_multiple_of(4);
    }
    let mut head = 0;
    for (tag, table) in tables {
        if &tag == b"head" {
            head = out.len();
        }
        out.extend(table);
        out.resize(out.len().next_multiple_of(4), 0);
    }
    let whole = 0xb1b0_afbau32.wrapping_sub(sum(&out));
    out[head + 8..head + 12].copy_from_slice(&whole.to_be_bytes());
    Some(out)
}
