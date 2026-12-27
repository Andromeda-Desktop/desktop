//! Pictures with a part of them made black: the pixels themselves, and those of what makes them fade.

use super::Draw;
use super::follow::{boxed, inverse, on};
use crate::copy::{Pixels, channels, filters, open_jpeg, save_jpeg};
use crate::doc::{Doc, packed};
use crate::object::{Dict, Id, Obj, Stream, numbers};
use crate::placed::Matrix;
use crate::qpdf::Decode;
use std::sync::Arc;

/// What to put in the place.
#[derive(Clone, Copy, PartialEq)]
enum Fill {
    /// No light.
    Black,
    /// Of what makes a picture fade: nothing is seen through.
    Full,
}

/// A picture of the file with the places of the page black; `at` puts its unit square there. `None`: it cannot be
/// opened.
pub(super) fn blacken(doc: &mut Doc, object: &Obj, dict: &Dict, at: Matrix, places: &[[f64; 4]], draw: &mut Draw) -> Option<Id> {
    let mut new = one(doc, object, dict, (at, places), Fill::Black, draw)?;
    for key in ["SMask", "Mask"] {
        let Some(cover) = dict.get(key).filter(|c| matches!(doc.resolve(c), Obj::Stream(_))).cloned() else { continue };
        let own = doc.resolve(&cover).dict()?.clone();
        let made = one(doc, &cover, &own, (at, places), Fill::Full, draw)?;
        new.dict.set(key, Obj::Ref(doc.add(made)));
    }
    Some(doc.add(new))
}

fn one(doc: &mut Doc, object: &Obj, dict: &Dict, (at, places): (Matrix, &[[f64; 4]]), fill: Fill, draw: &mut Draw) -> Option<Stream> {
    let side = |key: &str| doc.at(dict, key).int().and_then(|v| usize::try_from(v).ok()).filter(|v| *v > 0);
    let (width, height) = (side("Width")?, side("Height")?);
    let stencil = matches!(doc.at(dict, "ImageMask"), Obj::Bool(true));
    let (mut pixels, photo) = if let Some(open) = own(doc, object, dict, width, height).filter(|_| !stencil) {
        open
    } else {
        let alone = alone(doc, object, dict, width, height)?;
        let (width, height, rgb) = draw(&alone, width, height)?;
        if rgb.len() < width * height * 3 {
            return None;
        }
        let plain = rgb.as_chunks::<3>().0.iter().take(width * height).all(|p| p[0].abs_diff(p[1]) < 3 && p[1].abs_diff(p[2]) < 3);
        let pixels = if plain || stencil || fill == Fill::Full {
            Pixels { width, height, channels: 1, data: rgb.as_chunks::<3>().0.iter().take(width * height).map(|p| p[1]).collect() }
        } else {
            Pixels { width, height, channels: 3, data: rgb }
        };
        (pixels, false)
    };
    // Where a stencil is black, it paints.
    let value = if fill == Fill::Full && !stencil { 255 } else { 0 };
    for place in places {
        black(&mut pixels, at, *place, value);
    }
    let mut out = dict.clone();
    for key in ["Filter", "DecodeParms", "Length", "DL", "Decode", "Metadata", "PieceInfo", "Alternates", "OPI", "Thumb", "SMask", "Mask", "SMaskInData", "StructParent"] {
        out.remove(key);
    }
    if let Some(Obj::Array(key)) = dict.get("Mask") {
        out.set("Mask", Obj::Array(key.clone()));
    }
    out.set("Width", i64::try_from(pixels.width).ok()?);
    out.set("Height", i64::try_from(pixels.height).ok()?);
    let two = pixels.channels == 1 && pixels.data.iter().all(|v| *v < 8 || *v > 247);
    if stencil || (two && !photo) {
        // One bit each, a row to whole bytes.
        out.set("BitsPerComponent", 1);
        if !stencil {
            out.set("ColorSpace", "DeviceGray");
        }
        let mut bits = Vec::with_capacity(pixels.width.div_ceil(8) * pixels.height);
        for row in pixels.data.chunks_exact(pixels.width) {
            bits.extend(row.chunks(8).map(|some| some.iter().enumerate().fold(0u8, |b, (i, v)| b | u8::from(*v > 127) << (7 - i))));
        }
        return Some(small(out, pixels.width, bits));
    }
    out.set("BitsPerComponent", 8);
    let keeps = dict.get("ColorSpace").and_then(|s| channels(doc, s)) == Some(pixels.channels) && !dict.has("Decode");
    if !keeps {
        out.set("ColorSpace", if pixels.channels == 1 { "DeviceGray" } else { "DeviceRGB" });
    }
    if pixels.channels != 4 && (photo || (fill == Fill::Black && crate::copy::looks_like_photo(&pixels))) {
        out.set("Filter", "DCTDecode");
        return Some(Stream { dict: out, data: Some(Arc::new(save_jpeg(&pixels, 92)?)) });
    }
    Some(packed(out, pixels.data))
}

/// Bits, packed by how each row differs from the one above it.
fn small(mut dict: Dict, width: usize, bits: Vec<u8>) -> Stream {
    let long = width.div_ceil(8);
    let mut rows = Vec::with_capacity(bits.len() + bits.len() / long.max(1));
    let mut above = vec![0u8; long];
    for row in bits.chunks_exact(long) {
        rows.push(2);
        rows.extend(row.iter().zip(&above).map(|(a, b)| a.wrapping_sub(*b)));
        above.copy_from_slice(row);
    }
    let made = packed(Dict::new(), rows);
    if made.dict.has("Filter") {
        dict.set("Filter", "FlateDecode");
        let columns = i64::try_from(width).unwrap_or(0);
        dict.set("DecodeParms", Dict::new().with("Predictor", 12).with("Colors", 1).with("BitsPerComponent", 1).with("Columns", columns));
        Stream { dict, data: made.data }
    } else {
        Stream { dict, data: Some(Arc::new(bits)) }
    }
}

/// The pixels of a picture that is stored in a plain way, and whether as a JPEG.
fn own(doc: &Doc, object: &Obj, dict: &Dict, width: usize, height: usize) -> Option<(Pixels, bool)> {
    if doc.at(dict, "BitsPerComponent").int() != Some(8) || dict.has("Decode") {
        return None;
    }
    let count = channels(doc, dict.get("ColorSpace")?)?;
    let id = object.id()?;
    let kinds = filters(doc, dict);
    if kinds.last().is_some_and(|k| k == b"DCTDecode") {
        let raw = doc.data(id, Decode::None)?;
        let raw = match kinds.as_slice() {
            [_] => raw,
            [first, _] if first == b"FlateDecode" => crate::doc::inflate(&raw)?,
            _ => return None,
        };
        let pixels = open_jpeg(&raw, count)?;
        return (pixels.width == width && pixels.height == height).then_some((pixels, true));
    }
    if !kinds.iter().all(|k| matches!(k.as_slice(), b"FlateDecode" | b"LZWDecode" | b"ASCII85Decode" | b"ASCIIHexDecode" | b"RunLengthDecode")) {
        return None;
    }
    let mut data = doc.data(id, Decode::General)?;
    let long = width.checked_mul(height)?.checked_mul(count)?;
    if count == 4 || data.len() < long {
        return None;
    }
    data.truncate(long);
    Some((Pixels { width, height, channels: count, data }, false))
}

fn black(pixels: &mut Pixels, at: Matrix, area: [f64; 4], value: u8) {
    let Some(back) = inverse(at) else { return };
    let place = boxed(back, area);
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
    let range = |from: f64, to: f64, side: usize| {
        let at = |v: f64| (v * side as f64).clamp(0.0, side as f64);
        ((at(from) - 0.5).floor().max(0.0) as usize, ((at(to) + 0.5).ceil() as usize).min(side))
    };
    let (x0, x1) = range(place[0], place[2], pixels.width);
    let (y0, y1) = range(1.0 - place[3], 1.0 - place[1], pixels.height);
    let slanted = at[0].abs().min(at[1].abs()) > 1e-6 * at[0].abs().max(at[1].abs());
    for y in y0..y1 {
        let row = y * pixels.width;
        if slanted {
            // By each pixel's middle, with room for one more at the edges.
            #[allow(clippy::cast_precision_loss)]
            let (w, h) = (pixels.width as f64, pixels.height as f64);
            let (rx, ry) = ((at[0].abs() / w + at[2].abs() / h) * 1.5, (at[1].abs() / w + at[3].abs() / h) * 1.5);
            for x in x0..x1 {
                #[allow(clippy::cast_precision_loss)]
                let p = on(at, ((x as f64 + 0.5) / w, 1.0 - (y as f64 + 0.5) / h));
                if p.0 > area[0] - rx && p.0 < area[2] + rx && p.1 > area[1] - ry && p.1 < area[3] + ry {
                    pixels.data[(row + x) * pixels.channels..(row + x + 1) * pixels.channels].fill(value);
                }
            }
            continue;
        }
        pixels.data[(row + x0) * pixels.channels..(row + x1) * pixels.channels].fill(value);
    }
}

/// A file with one page that is this picture, each of its pixels a point: for a reader that knows every kind.
fn alone(doc: &Doc, object: &Obj, dict: &Dict, width: usize, height: usize) -> Option<Vec<u8>> {
    const EMPTY: &[u8] = b"%PDF-1.7\n1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n2 0 obj\n<</Type/Pages/Kids[3 0 R]/Count 1>>\nendobj\n3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 1 1]>>\nendobj\ntrailer\n<</Root 1 0 R/Size 4>>\n%%EOF\n";
    let mut out = Doc::open(EMPTY.to_vec(), b"").ok()?;
    let mut dict = dict.clone();
    for key in ["SMask", "Mask", "Metadata", "Alternates", "OPI", "SMaskInData", "Intent"] {
        dict.remove(key);
    }
    dict.set("Interpolate", Obj::Bool(false));
    let data = match doc.resolve(object) {
        Obj::Stream(Stream { data: Some(data), .. }) => data,
        _ => Arc::new(doc.data(object.id()?, Decode::None)?),
    };
    let picture = out.import(doc, &Obj::Dict(dict));
    let picture = out.add(Stream { dict: picture.dict()?.clone(), data: Some(data) });
    let contents = out.add_stream(Dict::new(), format!("0 g {width} 0 0 {height} 0 0 cm /P Do").into_bytes());
    let page = out.pages().first()?.id;
    #[allow(clippy::cast_precision_loss)]
    let area = numbers(&[0.0, 0.0, width as f64, height as f64]);
    out.change(page, |d| {
        d.set("MediaBox", area);
        d.set("Contents", Obj::Ref(contents));
        d.set("Resources", Dict::new().with("XObject", Dict::new().with("P", Obj::Ref(picture))));
    });
    out.commit(vec![0]);
    Some(out.current().as_ref().to_vec())
}
