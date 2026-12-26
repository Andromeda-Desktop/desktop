//! A photo or another picture as a page of its own.

use crate::copy::{jpeg, many_colors_in, plain_jpeg};
use crate::doc::{Doc, packed};
use crate::marks::Picture;
use crate::object::{Dict, Obj, numbers, write_real};
use crate::pages::plant;

pub enum Photo<'a> {
    /// A JPEG file. It goes in as it is, without what it tells about its place and camera.
    Jpeg(&'a [u8]),
    Plain(&'a Picture),
}

/// How a camera held on its side says which way is up: Exif's orientation, 1 to 8.
fn orientation(exif: &[u8]) -> u16 {
    let find = || {
        let little = exif.starts_with(b"II");
        let u16_at = |at: usize| {
            let b: [u8; 2] = exif.get(at..at + 2)?.try_into().ok()?;
            Some(if little { u16::from_le_bytes(b) } else { u16::from_be_bytes(b) })
        };
        let b: [u8; 4] = exif.get(4..8)?.try_into().ok()?;
        let start = if little { u32::from_le_bytes(b) } else { u32::from_be_bytes(b) } as usize;
        (0..usize::from(u16_at(start)?)).map(|i| start + 2 + i * 12).find(|&at| u16_at(at) == Some(0x0112)).and_then(|at| u16_at(at + 8))
    };
    find().filter(|o| (1..=8).contains(o)).unwrap_or(1)
}

fn image(width: u32, height: u32, space: &str) -> Dict {
    Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Image")
        .with("Width", width)
        .with("Height", height)
        .with("ColorSpace", space)
        .with("BitsPerComponent", 8)
}

/// Puts a page with this picture on it before page `at`. The page has the size of the one beside it, turned the way the
/// picture is; the picture is as large as fits. False when it is no picture or `at` is past the end.
pub fn page(doc: &mut Doc, at: usize, photo: &Photo<'_>) -> bool {
    const LEAST_QUALITY: u8 = 92;
    let pages = doc.pages();
    if at > pages.len() {
        return false;
    }
    let Some(near) = pages.get(at.saturating_sub(1)) else { return false };
    let (width, height, up, object) = match photo {
        Photo::Jpeg(data) => {
            let mut decoder = jpeg_decoder::Decoder::new(*data);
            if decoder.read_info().is_err() {
                return false;
            }
            let Some(info) = decoder.info() else { return false };
            let space = match info.pixel_format {
                jpeg_decoder::PixelFormat::L8 => "DeviceGray",
                jpeg_decoder::PixelFormat::RGB24 => "DeviceRGB",
                jpeg_decoder::PixelFormat::CMYK32 => "DeviceCMYK",
                jpeg_decoder::PixelFormat::L16 => return false,
            };
            let up = decoder.exif_data().map_or(1, orientation);
            let mut dict = image(u32::from(info.width), u32::from(info.height), space).with("Filter", "DCTDecode");
            if space == "DeviceCMYK" && data.windows(5).take(4096).any(|w| w == b"Adobe") {
                // Adobe's apps write ink upside down and leave this name to say so.
                dict.set("Decode", numbers(&[1.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0, 0.0]));
            }
            let plain = plain_jpeg(data).map_or_else(|| data.to_vec(), |(plain, _)| plain);
            (f64::from(info.width), f64::from(info.height), up, doc.add_stream(dict, plain))
        }
        Photo::Plain(p) => {
            let (w, h) = (p.width as usize, p.height as usize);
            if w == 0 || h == 0 || p.rgb.len() != w * h * 3 || p.alpha.len() != w * h {
                return false;
            }
            let solid = p.alpha.iter().all(|&a| a == 255);
            let photo = if solid && many_colors_in(w, h, &p.rgb) { jpeg(w, h, p.rgb.clone(), LEAST_QUALITY) } else { None };
            let object = if let Some(data) = photo {
                doc.add_stream(image(p.width, p.height, "DeviceRGB").with("Filter", "DCTDecode"), data)
            } else {
                let mut dict = image(p.width, p.height, "DeviceRGB");
                if !solid {
                    let cover = doc.add(packed(image(p.width, p.height, "DeviceGray"), p.alpha.clone()));
                    dict.set("SMask", cover);
                }
                doc.add(packed(dict, p.rgb.clone()))
            };
            (f64::from(p.width), f64::from(p.height), 1, object)
        }
    };
    let (shown_w, shown_h) = if up >= 5 { (height, width) } else { (width, height) };
    let (short, long) = {
        let (w, h) = near.size();
        (w.min(h), w.max(h))
    };
    let (w, h) = if shown_w > shown_h { (long, short) } else { (short, long) };
    let scale = (w / shown_w).min(h / shown_h);
    let (iw, ih) = (shown_w * scale, shown_h * scale);
    let (x, y) = ((w - iw) / 2.0, (h - ih) / 2.0);
    // Where the unit square's corners go, for each way the camera was held.
    let matrix = match up {
        2 => [-iw, 0.0, 0.0, ih, x + iw, y],
        3 => [-iw, 0.0, 0.0, -ih, x + iw, y + ih],
        4 => [iw, 0.0, 0.0, -ih, x, y + ih],
        5 => [0.0, -ih, -iw, 0.0, x + iw, y + ih],
        6 => [0.0, -ih, iw, 0.0, x, y + ih],
        7 => [0.0, ih, iw, 0.0, x, y],
        8 => [0.0, ih, -iw, 0.0, x + iw, y],
        _ => [iw, 0.0, 0.0, ih, x, y],
    };
    let mut content = b"q ".to_vec();
    for v in matrix {
        write_real(v, &mut content);
        content.push(b' ');
    }
    content.extend_from_slice(b"cm /Picture Do Q\n");
    let content = doc.add(packed(Dict::new(), content));
    let new = doc.add(
        Dict::new()
            .with("Type", "Page")
            .with("MediaBox", numbers(&[0.0, 0.0, w, h]))
            .with("Resources", Dict::new().with("XObject", Dict::new().with("Picture", object)))
            .with("Contents", Obj::Ref(content)),
    );
    let mut ids: Vec<_> = pages.iter().map(|p| p.id).collect();
    ids.insert(at, new);
    plant(doc, &ids);
    crate::pages::finish(doc, at, ids.len(), false);
    true
}
