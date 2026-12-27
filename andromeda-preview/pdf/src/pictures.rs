//! The pictures in a document as files of their own: a JPEG as it is, any other as it shows.

use crate::copy::{as_jpeg, channels, filters};
use crate::doc::Doc;
use crate::object::{Dict, Id, Obj, numbers};
use crate::placed::{Matrix, Place, contents, inherited, places_on, times};
use crate::qpdf::{Decode, Write};
use std::collections::{HashMap, HashSet};
use std::hash::{DefaultHasher, Hash, Hasher};
use std::ops::Range;

/// Pictures with a side of fewer pixels are lines, dots and shadows.
const SMALL: f64 = 24.0;
/// Shapes in the colour of the letters are pictures from this many points a side; smaller ones are signs.
const SIGN: f64 = 36.0;
/// The longest side a picture is drawn with, and the most pixels: past these it is drawn smaller.
const LONGEST: f64 = 16_000.0;
const MOST: f64 = 64_000_000.0;

/// A picture as a reader sees it.
#[derive(Clone, Debug, PartialEq)]
pub struct Picture {
    /// Where it shows largest.
    pub page: u32,
    /// Its box there, in the page's own space.
    pub area: [f64; 4],
    /// Whether its file is a JPEG; else it is drawn without loss.
    pub photo: bool,
    /// It is in the document as a JPEG and can come out as that.
    pub whole: bool,
    /// Its size in pixels, before the page is turned.
    size: (f64, f64),
    /// Some programs cut a picture into strips: all of them, each in its box of pixels from the bottom left.
    parts: Vec<(Id, Standing, [f64; 4])>,
    /// Quarter turns of the page.
    turns: u8,
    /// It has no colours of its own.
    ink: bool,
    /// Not all of it shows.
    fades: bool,
    /// A shape in one colour: ink, or a sign or shadow.
    shape: bool,
    /// The place of its last part in the order they are drawn in.
    order: u32,
    /// A page that was scanned: its paper, with the letters that lie on it.
    scan: bool,
}

/// Quarter turns to the right, after a flip from left to right.
type Standing = (u8, bool);

/// How a picture stands on its page; one that is askew stands the nearest way.
fn standing(m: Matrix) -> Standing {
    let [a, b, c, d, ..] = m;
    if a.abs() + d.abs() >= b.abs() + c.abs() {
        if d >= 0.0 { (0, a < 0.0) } else { (2, a > 0.0) }
    } else if c > 0.0 {
        (1, b > 0.0)
    } else {
        (3, b < 0.0)
    }
}

/// From the square of a picture to a box, standing that way.
fn stood((turns, flip): Standing, [x0, y0, x1, y1]: [f64; 4]) -> Matrix {
    let mut m = if flip { [-1.0, 0.0, 0.0, 1.0, 1.0, 0.0] } else { [1.0, 0.0, 0.0, 1.0, 0.0, 0.0] };
    for _ in 0..turns {
        m = times(m, [0.0, -1.0, 1.0, 0.0, 0.0, 1.0]);
    }
    times(m, [x1 - x0, 0.0, 0.0, y1 - y0, x0, y0])
}

/// A picture object where it shows.
struct Piece {
    id: Id,
    place: Place,
    standing: Standing,
    /// Pixels along the page's own axes.
    side: (f64, f64),
    ink: bool,
}

impl Piece {
    fn wide(&self) -> f64 {
        self.place.area[2] - self.place.area[0]
    }

    fn high(&self) -> f64 {
        self.place.area[3] - self.place.area[1]
    }

    /// Square with the page: its box is its own.
    fn square(&self) -> bool {
        let (w, h) = if self.standing.0 % 2 == 1 { (self.place.size.1, self.place.size.0) } else { self.place.size };
        (self.wide() - w).abs() < 0.01 * w && (self.high() - h).abs() < 0.01 * h
    }

    /// Whether the two are strips of one picture: they lie edge to edge, as wide and as fine as each other.
    fn goes_on(&self, other: &Self) -> bool {
        if self.place.page != other.place.page || !self.square() || !other.square() {
            return false;
        }
        let ([ax0, ay0, ax1, ay1], [bx0, by0, bx1, by1]) = (self.place.area, other.place.area);
        let near = |a: f64, b: f64, pixel: f64| (a - b).abs() < (1.5 * pixel).min(1.0) + 0.05;
        let (wide, high) = (self.wide() / self.side.0, self.high() / self.side.1);
        let same = |a: f64, b: f64| (a - b).abs() <= 1.0;
        let fine = |a: f64, b: f64| (a - b).abs() < 0.05 * a;
        let below = same(self.side.0, other.side.0)
            && near(ax0, bx0, wide)
            && near(ax1, bx1, wide)
            && (near(ay0, by1, high) || near(ay1, by0, high))
            && fine(high, other.high() / other.side.1)
            && self.high().min(other.high()) * 4.0 < self.wide();
        let beside = same(self.side.1, other.side.1)
            && near(ay0, by0, high)
            && near(ay1, by1, high)
            && (near(ax0, bx1, wide) || near(ax1, bx0, wide))
            && fine(wide, other.wide() / other.side.0)
            && self.wide().min(other.wide()) * 4.0 < self.high();
        below || beside
    }
}

fn side(doc: &Doc, dict: &Dict) -> Option<(f64, f64)> {
    #[allow(clippy::cast_precision_loss)]
    let long = |key: &str| doc.at(dict, key).int().filter(|v| *v > 0).map(|v| v as f64);
    Some((long("Width")?, long("Height")?))
}

fn pieces(doc: &Doc, pages: Range<usize>) -> Vec<Piece> {
    let mut out: Vec<Piece> = places_on(doc, pages)
        .into_iter()
        .filter_map(|(id, place)| {
            let object = doc.get(id);
            let dict = object.dict()?;
            let mut side = side(doc, dict)?;
            // How it fades can be finer than its colours.
            if let Some(cover) = cover(doc, dict).and_then(|c| self::side(doc, doc.get(c).dict()?)) {
                side = (side.0.max(cover.0), side.1.max(cover.1));
            }
            let standing = standing(place.matrix);
            if standing.0 % 2 == 1 {
                side = (side.1, side.0);
            }
            let ink = matches!(doc.at(dict, "ImageMask"), Obj::Bool(true));
            (place.size.0 > 0.0 && place.size.1 > 0.0).then_some(Piece { id, place, standing, side, ink })
        })
        .collect();
    out.sort_by_key(|p| (p.place.page, p.id));
    out
}

/// The picture that says how much of this one shows, unless all of it does.
fn cover(doc: &Doc, dict: &Dict) -> Option<Id> {
    let id = dict.get("SMask").or_else(|| dict.get("Mask")).and_then(Obj::id)?;
    let object = doc.get(id);
    let mask = object.dict()?;
    let full = !mask.has("Decode")
        && matches!(doc.at(mask, "BitsPerComponent").int(), Some(8))
        && !filters(doc, mask).iter().any(|f| matches!(f.as_slice(), b"DCTDecode" | b"JPXDecode" | b"JBIG2Decode" | b"CCITTFaxDecode"))
        && doc.data(id, Decode::General).is_some_and(|d| !d.is_empty() && d.iter().all(|v| *v == 255));
    (!full).then_some(id)
}

/// The pictures of some pages, in reading order, each one once. Lines, dots and small signs are not pictures to a reader.
#[must_use]
pub fn pictures(doc: &Doc, pages: Range<usize>) -> Vec<Picture> {
    let pieces = pieces(doc, pages);
    let mut taken = vec![false; pieces.len()];
    let mut out: Vec<Picture> = Vec::new();
    for first in 0..pieces.len() {
        if std::mem::replace(&mut taken[first], true) {
            continue;
        }
        let mut group = vec![first];
        let mut at = 0;
        while let Some(&one) = group.get(at) {
            // The pieces are in the order of their pages.
            let page = pieces[one].place.page;
            for (next, piece) in pieces.iter().enumerate().skip(first + 1).take_while(|(_, p)| p.place.page == page) {
                if !taken[next] && pieces[one].goes_on(piece) {
                    taken[next] = true;
                    group.push(next);
                }
            }
            at += 1;
        }
        let group: Vec<&Piece> = group.into_iter().map(|i| &pieces[i]).collect();
        out.extend(joined(doc, &group));
    }
    scans(doc, &mut out);
    // Letters of a scan that are already in it, and shadows of photos.
    // And what lies under another picture is not seen.
    let papers: Vec<Picture> = out.iter().filter(|p| !p.shape).cloned().collect();
    out.retain(|p| {
        let over = |o: &Picture| o.order > p.order && !o.fades && !p.scan;
        !papers.iter().any(|o| o.page == p.page && (p.shape || over(o)) && inside(p.area, o.area))
    });
    let shown = doc.pages();
    #[allow(clippy::cast_possible_truncation)]
    out.sort_by_cached_key(|p| {
        let [x, y, ..] = shown[p.page as usize].rect_to_shown(p.area);
        (p.page, (y / 12.0).round() as i64, x.round() as i64)
    });
    let mut known = HashSet::new();
    out.retain(|p| known.insert(p.print(doc)));
    out
}

/// Scans keep their letters apart from the paper under them, in more pixels: such a page is one picture, as it shows.
fn scans(doc: &Doc, all: &mut Vec<Picture>) {
    let sides = |a: [f64; 4]| (a[2] - a[0]).max(0.0) * (a[3] - a[1]).max(0.0);
    let shown = doc.pages();
    let papers: Vec<usize> = (0..all.len()).filter(|&i| !all[i].shape && inside(shown[all[i].page as usize].area, all[i].area)).collect();
    let mut gone = HashSet::new();
    for paper in papers {
        let (page, whole) = (all[paper].page, sides(all[paper].area));
        // What lies on it: letters, or colours that show through letters over most of the page.
        let on: Vec<usize> = (0..all.len())
            .filter(|&i| i != paper && !gone.contains(&i) && all[i].page == page && inside(all[i].area, all[paper].area))
            .filter(|&i| all[i].ink || (all[i].fades && sides(all[i].area) > whole / 2.0))
            .collect();
        if gone.contains(&paper) || on.iter().map(|&i| sides(all[i].area)).sum::<f64>() < whole / 20.0 {
            continue;
        }
        let area = all[paper].area;
        let fine = on.iter().chain([&paper]).map(|&i| all[i].size.0 / (all[i].area[2] - all[i].area[0])).fold(0.0, f64::max);
        let (w, h) = (area[2] - area[0], area[3] - area[1]);
        let fine = fine.min(LONGEST / w.max(h)).min((MOST / (w * h)).sqrt());
        let one = &mut all[paper];
        one.size = ((w * fine).round().max(1.0), (h * fine).round().max(1.0));
        (one.scan, one.whole) = (true, false);
        gone.extend(on);
    }
    let mut at = 0..;
    all.retain(|_| !gone.contains(&at.next().unwrap_or(0)));
}

/// What a picture of one colour all over is.
#[derive(Clone, Copy, PartialEq)]
enum Flat {
    /// It has more colours than one.
    No,
    /// A shape: it shows here and not there.
    Shape,
    /// A plain box or a shadow, which fades nearly everywhere.
    Bare,
}

fn flat(doc: &Doc, id: Id) -> Flat {
    let open = |id: Id| {
        let object = doc.get(id);
        let dict = object.dict()?;
        let kinds = filters(doc, dict);
        if kinds.iter().any(|f| matches!(f.as_slice(), b"DCTDecode" | b"JPXDecode" | b"JBIG2Decode" | b"CCITTFaxDecode")) {
            return None;
        }
        let wide = usize::try_from(doc.at(dict, "Width").int()?).ok()?;
        let count = wide.checked_mul(usize::try_from(doc.at(dict, "Height").int()?).ok()?).filter(|n| *n > 0)?;
        let data = doc.data(id, Decode::General).filter(|d| !d.is_empty())?;
        Some((data, count, cover(doc, dict)))
    };
    let Some((data, count, cover)) = open(id) else { return Flat::No };
    // Below eight bits a colour a byte holds more than one pixel.
    let one = data.len() / count;
    if (one == 0 && !matches!(data[0], 0 | 255)) || data.chunks_exact(one.max(1)).any(|p| p != &data[..one.max(1)]) {
        return Flat::No;
    }
    let Some(cover) = cover else { return Flat::Bare };
    let soft = open(cover).is_some_and(|(mask, count, _)| {
        let (seen, soft) = mask.iter().filter(|v| **v > 0).fold((0, 0), |(n, soft), v| (n + 1, soft + usize::from(*v < 255)));
        mask.len() == count && soft * 2 > seen
    });
    if soft { Flat::Bare } else { Flat::Shape }
}

/// Whether nearly all of a box is in another.
fn inside(a: [f64; 4], b: [f64; 4]) -> bool {
    let shared = (a[2].min(b[2]) - a[0].max(b[0])).max(0.0) * (a[3].min(b[3]) - a[1].max(b[1])).max(0.0);
    shared > 0.8 * (a[2] - a[0]) * (a[3] - a[1])
}

/// The picture that these pieces make.
fn joined(doc: &Doc, group: &[&Piece]) -> Option<Picture> {
    let flats: Vec<Flat> = group.iter().map(|p| flat(doc, p.id)).collect();
    if flats.iter().all(|f| *f == Flat::Bare) {
        return None;
    }
    let main = group.iter().max_by(|a, b| (a.side.0 * a.side.1).total_cmp(&(b.side.0 * b.side.1)))?;
    let mut area = main.place.area;
    for piece in group {
        let [x0, y0, x1, y1] = piece.place.area;
        area = [area[0].min(x0), area[1].min(y0), area[2].max(x1), area[3].max(y1)];
    }
    let ink = group.iter().all(|p| p.ink);
    let one = group.len() == 1;
    // Pixels to a point; what was squeezed, as faxes are, comes out as it shows.
    let points = if main.standing.0 % 2 == 1 { (main.place.size.1, main.place.size.0) } else { main.place.size };
    let mut fine = (main.side.0 / points.0, main.side.1 / points.1);
    let photo = one.then(|| jpeg_of(doc, main.id)).flatten();
    let box_of = if one { [0.0, 0.0, points.0, points.1] } else { area };
    let long = |v: f64, fine: f64| (v * fine).round().max(1.0);
    if long(box_of[2] - box_of[0], fine.0).min(long(box_of[3] - box_of[1], fine.1)) < SMALL {
        return None;
    }
    if !(0.95..1.05).contains(&(fine.0 / fine.1)) {
        fine = (fine.0.max(fine.1), fine.0.max(fine.1));
    }
    let mut size = (long(box_of[2] - box_of[0], fine.0), long(box_of[3] - box_of[1], fine.1));
    if ink && (area[2] - area[0]).min(area[3] - area[1]) < SIGN {
        return None;
    }
    let less = (LONGEST / size.0.max(size.1)).min((MOST / (size.0 * size.1)).sqrt());
    if less < 1.0 {
        fine = (fine.0 * less, fine.1 * less);
        size = (long(box_of[2] - box_of[0], fine.0), long(box_of[3] - box_of[1], fine.1));
    }
    let parts = group
        .iter()
        .map(|p| {
            let [x0, y0, x1, y1] = if one { box_of } else { p.place.area };
            let (x, y) = (|v: f64| ((v - box_of[0]) * fine.0).round().min(size.0), |v: f64| ((v - box_of[1]) * fine.1).round().min(size.1));
            (p.id, p.standing, [x(x0), y(y0), x(x1), y(y1)])
        })
        .collect();
    let page = main.place.page;
    let turns = doc.pages().get(page as usize)?.turns;
    let fades = one && doc.get(main.id).dict().is_some_and(|d| cover(doc, d).is_some());
    let lossy = photo.is_some() || (one && lossy(doc, main.id));
    Some(Picture { page, area, photo: lossy, whole: photo == Some(true), size, parts, turns, ink, fades, shape: ink || flats.iter().all(|f| *f != Flat::No), order: group.iter().map(|p| p.place.order).max()?, scan: false })
}

/// Whether a picture lost some already, so that a JPEG of it loses nothing one sees.
fn lossy(doc: &Doc, id: Id) -> bool {
    let object = doc.get(id);
    let Some(dict) = object.dict() else { return false };
    filters(doc, dict).last().is_some_and(|f| matches!(f.as_slice(), b"DCTDecode" | b"JPXDecode"))
        && !dict.has("Mask")
        && !dict.has("SMaskInData")
        && cover(doc, dict).is_none()
}

/// Whether a picture can come out as the JPEG it is: `None` for one that is no JPEG or fades.
fn jpeg_of(doc: &Doc, id: Id) -> Option<bool> {
    let object = doc.get(id);
    let dict = object.dict()?;
    if !lossy(doc, id) {
        return None;
    }
    let data = as_jpeg(doc, id, dict)?;
    let inks = inks(&data)?;
    let plain = dict.get("ColorSpace").and_then(|s| channels(doc, s)) == Some(inks) && inks != 4;
    let same = match doc.at(dict, "Decode").array() {
        Some(v) => v.iter().enumerate().all(|(i, v)| v.number().is_some_and(|v| (v - f64::from(u8::from(i % 2 == 1))).abs() < 0.001)),
        None => true,
    };
    let parms = match doc.at(dict, "DecodeParms") {
        Obj::Array(each) => each.last().map(|p| doc.resolve(p)).unwrap_or_default(),
        other => other,
    };
    Some(plain && same && !parms.dict().is_some_and(|p| p.has("ColorTransform")))
}

/// A part of a JPEG: its kind and what it says.
type Head<'a> = (u8, &'a [u8]);

/// The parts of a JPEG before its picture, and where that starts.
fn heads(data: &[u8]) -> Option<(Vec<Head<'_>>, usize)> {
    let mut out = Vec::new();
    let mut at = 2;
    loop {
        let [0xff, kind] = *data.get(at..at + 2)? else { return None };
        if kind == 0xff {
            at += 1;
            continue;
        }
        if kind == 0xda {
            return Some((out, at));
        }
        let len = usize::from(u16::from_be_bytes([*data.get(at + 2)?, *data.get(at + 3)?]));
        out.push((kind, data.get(at + 4..at + 2 + len)?));
        at += 2 + len;
    }
}

/// How many colours a JPEG has.
fn inks(data: &[u8]) -> Option<usize> {
    let (heads, _) = heads(data)?;
    let frame = heads.iter().find(|(kind, _)| matches!(kind, 0xc0..=0xc3 | 0xc5..=0xc7 | 0xc9..=0xcb | 0xcd..=0xcf))?.1;
    // Twelve bits a colour is more than most programs open.
    (frame.first() == Some(&8)).then(|| frame.get(5).map(|n| usize::from(*n)))?
}

const EXIF: &[u8] = b"Exif\0\0";
const PROFILE: &[u8] = b"ICC_PROFILE\0";

/// Where an Exif part says which way up the picture is, and whether its numbers start with their large end.
fn way_up(part: &[u8]) -> Option<(usize, bool)> {
    let tiff = part.strip_prefix(EXIF)?;
    let large = match tiff.get(..2)? {
        b"MM" => true,
        b"II" => false,
        _ => return None,
    };
    let two = |at: usize| {
        let b = [*tiff.get(at)?, *tiff.get(at + 1)?];
        Some(if large { u16::from_be_bytes(b) } else { u16::from_le_bytes(b) })
    };
    let four = |at: usize| {
        let b: [u8; 4] = tiff.get(at..at + 4)?.try_into().ok()?;
        usize::try_from(if large { u32::from_be_bytes(b) } else { u32::from_le_bytes(b) }).ok()
    };
    let list = four(4)?;
    (0..usize::from(two(list)?)).map(|i| list + 2 + 12 * i).find(|at| two(*at) == Some(0x0112)).map(|at| (EXIF.len() + at + 8, large))
}

/// A JPEG that says which way up it is, and with its colours' profile.
fn told(data: &[u8], way: u8, profile: Option<&[u8]>) -> Option<Vec<u8>> {
    let (heads, end) = heads(data)?;
    let mut out = data[..2].to_vec();
    let put = |out: &mut Vec<u8>, kind: u8, parts: &[&[u8]]| -> Option<()> {
        out.extend([0xff, kind]);
        out.extend(u16::try_from(2 + parts.iter().map(|p| p.len()).sum::<usize>()).ok()?.to_be_bytes());
        parts.iter().for_each(|p| out.extend_from_slice(p));
        Some(())
    };
    let mut said = way == 1;
    let known = heads.iter().any(|(kind, part)| *kind == 0xe2 && part.starts_with(PROFILE));
    let mut new = Vec::new();
    let mut rest = Vec::new();
    for (kind, part) in &heads {
        if *kind == 0xe1 && part.starts_with(EXIF) {
            let mut part = part.to_vec();
            if let Some((at, large)) = way_up(&part) {
                let value = if large { [0, way] } else { [way, 0] };
                part.get_mut(at..at + 2)?.copy_from_slice(&value);
                said = true;
            } else if way != 1 {
                continue;
            }
            put(&mut rest, *kind, &[&part])?;
        } else if *kind == 0xe0 && rest.is_empty() {
            put(&mut out, *kind, &[part])?;
        } else {
            put(&mut rest, *kind, &[part])?;
        }
    }
    if !said {
        // One entry: which way up.
        put(&mut new, 0xe1, &[EXIF, b"MM\0\x2a\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0", &[way], b"\0\0\0\0\0\0"])?;
    }
    if let Some(profile) = profile.filter(|p| !known && !p.is_empty()) {
        let chunks = profile.chunks(65_000);
        let count = u8::try_from(chunks.len()).ok()?;
        for (i, chunk) in (1..=count).zip(chunks) {
            put(&mut new, 0xe2, &[PROFILE, &[i, count], chunk])?;
        }
    }
    out.extend(new);
    out.extend(rest);
    out.extend_from_slice(&data[end..]);
    Some(out)
}

impl Picture {
    /// The same for the same picture, whichever object holds it.
    fn print(&self, doc: &Doc) -> u64 {
        let mut hash = DefaultHasher::new();
        (self.turns, self.scan.then_some(self.page)).hash(&mut hash);
        for (id, standing, area) in &self.parts {
            standing.hash(&mut hash);
            area.map(f64::to_bits).hash(&mut hash);
            doc.data(*id, Decode::None).hash(&mut hash);
            let object = doc.get(*id);
            let mask = object.dict().and_then(|d| d.get("SMask").or_else(|| d.get("Mask"))).and_then(Obj::id);
            mask.and_then(|m| doc.data(m, Decode::None)).hash(&mut hash);
        }
        hash.finish()
    }

    /// The JPEG it is in the document, which every bit of the picture is in; it says which way up it is.
    #[must_use]
    pub fn jpeg(&self, doc: &Doc) -> Option<Vec<u8>> {
        let &[(id, (turns, flip), _)] = self.parts.as_slice() else { return None };
        let object = doc.get(id);
        let dict = object.dict()?;
        let data = as_jpeg(doc, id, dict).filter(|_| self.whole)?;
        let way = match ((turns + self.turns) % 4, flip) {
            (0, false) => 1,
            (0, true) => 2,
            (2, false) => 3,
            (2, true) => 4,
            (3, true) => 5,
            (1, false) => 6,
            (1, true) => 7,
            _ => 8,
        };
        let space = doc.at(dict, "ColorSpace");
        let profile = space
            .array()
            .filter(|s| s.first().is_some_and(|n| doc.resolve(n).name() == Some(b"ICCBased")))
            .and_then(|s| doc.data(s.get(1)?.id()?, Decode::General));
        Some(told(&data, way, profile.as_deref()).unwrap_or(data))
    }
}

/// What a page draws, as one thing.
fn shown_page(doc: &mut Doc, page: u32) -> Option<Id> {
    let page = *doc.pages().get(page as usize)?;
    let object = doc.get(page.id);
    let dict = object.dict()?;
    let form = Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", numbers(&page.area))
        .with("Resources", inherited(doc, dict, "Resources"));
    let data = contents(doc, dict);
    Some(doc.add_stream(form, data))
}

/// A document with a page for each of the pictures: drawn with one pixel to the point, a page is the picture.
#[must_use]
pub fn sheets(mut doc: Doc, pictures: &[Picture]) -> Option<Vec<u8>> {
    let tree = doc.add(Dict::new());
    let mut kids = Vec::new();
    let mut seen: HashMap<Id, ()> = HashMap::new();
    for picture in pictures {
        let (w, h) = picture.size;
        let mut names = Dict::new();
        if picture.scan {
            names.set("P0", Obj::Ref(shown_page(&mut doc, picture.page)?));
        }
        let mut text = if picture.scan {
            let [x0, y0, x1, y1] = picture.area;
            let fine = (w / (x1 - x0), h / (y1 - y0));
            format!("{} 0 0 {} {} {} cm /P0 Do\n", fine.0, fine.1, -x0 * fine.0, -y0 * fine.1)
        } else if picture.ink { format!("1 g 0 0 {w} {h} re f 0 g\n") } else { String::new() };
        for (n, (id, standing, area)) in picture.parts.iter().enumerate().filter(|_| !picture.scan) {
            let m = stood(*standing, *area);
            text += &format!("q {} {} {} {} {} {} cm /P{n} Do Q\n", m[0], m[1], m[2], m[3], m[4], m[5]);
            names.set(&format!("P{n}"), Obj::Ref(*id));
            if seen.insert(*id, ()).is_none() {
                // One that a reader can switch off is a picture all the same.
                doc.change(*id, |d| drop(d.remove("OC")));
            }
        }
        let text = doc.add_stream(Dict::new(), text.into_bytes());
        let page = Dict::new()
            .with("Type", "Page")
            .with("Parent", Obj::Ref(tree))
            .with("MediaBox", numbers(&[0.0, 0.0, w, h]))
            .with("Rotate", i64::from(picture.turns) * 90)
            .with("Contents", Obj::Ref(text))
            .with("Resources", Dict::new().with("XObject", names));
        kids.push(Obj::Ref(doc.add(page)));
    }
    let count = i64::try_from(kids.len()).ok()?;
    doc.set(tree, Dict::new().with("Type", "Pages").with("Count", count).with("Kids", Obj::Array(kids)));
    let root = doc.root_id();
    doc.set(root, Dict::new().with("Type", "Catalog").with("Pages", Obj::Ref(tree)));
    doc.commit_whole(Vec::new());
    doc.save_whole(&Write::default()).ok()
}
