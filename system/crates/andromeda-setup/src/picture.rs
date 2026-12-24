//! Takes what a picture file says about its making (place, camera, dates) out of it. The input is not trusted.

use crate::Reason;
use std::borrow::Cow;

pub const EXTENSIONS: &[&str] = &["png", "jpg", "jpeg", "webp", "avif", "jxl", "bmp", "gif", "svg"];

const PNG: &[u8] = b"\x89PNG\r\n\x1a\n";
const JXL_BOXES: &[u8] = b"\0\0\0\x0cJXL \r\n\x87\n";
/// What shows that an AVIF or JPEG XL file carries details; neither is rewritten here.
const DETAIL_MARKS: &[&[u8]] = &[b"Exif", b"ns.adobe.com/", b"application/rdf+xml", b"brob", b"xml ", b"jumb", b"c2pa"];

#[derive(Clone, Copy, PartialEq)]
enum Kind {
    Jpeg,
    Png,
    Webp,
    Gif,
    Bmp,
    Avif,
    Jxl,
}

fn read<const N: usize>(bytes: &[u8], at: usize) -> Option<[u8; N]> {
    bytes.get(at..)?.first_chunk::<N>().copied()
}

fn span(bytes: &[u8], at: usize, length: usize) -> Option<&[u8]> {
    bytes.get(at..)?.get(..length)
}

fn avif(bytes: &[u8]) -> bool {
    let Some(size) = read(bytes, 0).map(u32::from_be_bytes) else { return false };
    let size = usize::try_from(size).unwrap_or(usize::MAX).min(bytes.len());
    span(bytes, 4, 4) == Some(b"ftyp")
        && bytes.get(8..size).is_some_and(|brands| brands.chunks(4).any(|brand| brand == b"avif" || brand == b"avis"))
}

fn kind(bytes: &[u8]) -> Option<Kind> {
    if bytes.starts_with(&[0xFF, 0xD8, 0xFF]) {
        Some(Kind::Jpeg)
    } else if bytes.starts_with(PNG) {
        Some(Kind::Png)
    } else if bytes.starts_with(b"RIFF") && span(bytes, 8, 4) == Some(b"WEBP") {
        Some(Kind::Webp)
    } else if bytes.starts_with(b"GIF87a") || bytes.starts_with(b"GIF89a") {
        Some(Kind::Gif)
    } else if bytes.starts_with(b"BM") && span(bytes, 6, 4) == Some(&[0; 4]) {
        Some(Kind::Bmp)
    } else if bytes.starts_with(&[0xFF, 0x0A]) || bytes.starts_with(JXL_BOXES) {
        Some(Kind::Jxl)
    } else {
        avif(bytes).then_some(Kind::Avif)
    }
}

/// Whether the content is a picture of a kind known here.
pub fn is_picture(bytes: &[u8]) -> bool {
    kind(bytes).is_some()
}

/// Whether the content is a picture that can carry details, whatever its name says.
pub fn can_hold_details(bytes: &[u8]) -> bool {
    kind(bytes).is_some_and(|kind| kind != Kind::Bmp)
}

fn is_svg(bytes: &[u8]) -> bool {
    std::str::from_utf8(bytes).is_ok_and(|text| {
        !text.contains('\0') && text.trim_start_matches(|c: char| c == '\u{feff}' || c.is_whitespace()).starts_with('<')
    })
}

/// The picture without its details. `extension` is in lower case; the content decides how it is read.
pub fn clean<'a>(extension: &str, bytes: &'a [u8]) -> Result<Cow<'a, [u8]>, Reason> {
    let cleaned = if extension == "svg" {
        is_svg(bytes).then_some(Cow::Borrowed(bytes))
    } else {
        match kind(bytes) {
            Some(Kind::Jpeg) => jpeg(bytes).map(Cow::Owned),
            Some(Kind::Png) => png(bytes).map(Cow::Owned),
            Some(Kind::Webp) => webp(bytes).map(Cow::Owned),
            Some(Kind::Gif) => gif(bytes).map(Cow::Owned),
            Some(Kind::Bmp) => Some(Cow::Borrowed(bytes)),
            Some(Kind::Avif | Kind::Jxl) => {
                let detailed = DETAIL_MARKS.iter().any(|mark| bytes.windows(mark.len()).any(|w| w == *mark));
                (!detailed).then_some(Cow::Borrowed(bytes))
            }
            None => None,
        }
    };
    cleaned.ok_or(Reason::Details)
}

fn exif_orientation(body: &[u8]) -> Option<u16> {
    let tiff = body.strip_prefix(b"Exif\0\0")?;
    let little = match tiff.get(..4)? {
        b"II*\0" => true,
        b"MM\0*" => false,
        _ => return None,
    };
    let short = |at| read(tiff, at).map(if little { u16::from_le_bytes } else { u16::from_be_bytes });
    let long = read(tiff, 4).map(if little { u32::from_le_bytes } else { u32::from_be_bytes })?;
    let directory = usize::try_from(long).ok()?;
    (0..usize::from(short(directory)?))
        .map_while(|index| {
            let at = directory.checked_add(2 + index * 12)?;
            Some((short(at)?, at))
        })
        .find(|&(tag, _)| tag == 0x0112)
        .and_then(|(_, at)| short(at.checked_add(8)?))
}

/// An EXIF segment that says how to turn the picture and nothing else.
fn orientation_segment(orientation: u16) -> Vec<u8> {
    let mut segment = b"\xFF\xE1\0\x22Exif\0\0MM\0*\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01".to_vec();
    segment.extend(orientation.to_be_bytes());
    segment.extend([0; 6]);
    segment
}

/// Where the coded data of a scan that starts at `at` ends: the next marker that is no stuffed byte or restart.
fn scan_end(bytes: &[u8], mut at: usize) -> Option<usize> {
    loop {
        let mark = at + bytes.get(at..)?.iter().position(|&b| b == 0xFF)?;
        match bytes.get(mark + 1)? {
            0x00 | 0xD0..=0xD7 => at = mark + 2,
            0xFF => at = mark + 1,
            _ => return Some(mark),
        }
    }
}

fn jpeg(bytes: &[u8]) -> Option<Vec<u8>> {
    let mut out = vec![0xFF, 0xD8];
    let mut at = 2;
    let mut orientation = None;
    // The orientation goes after the start and the JFIF segments, which have to come first.
    let mut first = out.len();
    loop {
        if bytes.get(at) != Some(&0xFF) {
            return None;
        }
        while bytes.get(at) == Some(&0xFF) {
            at += 1;
        }
        let code = *bytes.get(at)?;
        at += 1;
        match code {
            0xD9 => break,
            0x01 | 0xD0..=0xD7 => {
                out.extend([0xFF, code]);
                continue;
            }
            0x00 | 0xD8 => return None,
            _ => {}
        }
        let length = usize::from(u16::from_be_bytes(read(bytes, at)?));
        let segment = span(bytes, at, length)?;
        let body = segment.get(2..)?;
        at += length;
        let keep = match code {
            0xE1 => {
                orientation = orientation.or_else(|| exif_orientation(body));
                false
            }
            0xE2 => body.starts_with(b"ICC_PROFILE\0"),
            0xC0..=0xCF | 0xDA..=0xDF | 0xE0 | 0xEE => true,
            _ => false,
        };
        if keep {
            let start = out.len();
            out.extend([0xFF, code]);
            out.extend_from_slice(segment);
            if code == 0xE0 && start == first {
                first = out.len();
            }
        }
        if code == 0xDA {
            let end = scan_end(bytes, at)?;
            out.extend_from_slice(bytes.get(at..end)?);
            at = end;
        }
    }
    out.extend([0xFF, 0xD9]);
    if let Some(turned @ 2..=8) = orientation {
        out.splice(first..first, orientation_segment(turned));
    }
    Some(out)
}

/// Keeps the critical chunks (upper-case first letter) and those that say how the picture looks or moves.
fn png(bytes: &[u8]) -> Option<Vec<u8>> {
    let mut out = bytes.get(..PNG.len())?.to_vec();
    let mut at = PNG.len();
    loop {
        let length = usize::try_from(u32::from_be_bytes(read(bytes, at)?)).ok()?;
        let name: [u8; 4] = read(bytes, at + 4)?;
        let chunk = span(bytes, at, length.checked_add(12)?)?;
        let looks = matches!(
            &name,
            b"cHRM"
                | b"gAMA"
                | b"iCCP"
                | b"sBIT"
                | b"sRGB"
                | b"cICP"
                | b"mDCV"
                | b"cLLI"
                | b"bKGD"
                | b"hIST"
                | b"tRNS"
                | b"pHYs"
                | b"sPLT"
                | b"acTL"
                | b"fcTL"
                | b"fdAT"
        );
        if name[0].is_ascii_uppercase() || looks {
            out.extend_from_slice(chunk);
        }
        if &name == b"IEND" {
            return Some(out);
        }
        at += chunk.len();
    }
}

/// The first RIFF chunk of `data`: its name, the length it states and its bytes, which end on an even offset.
fn riff_chunk(data: &[u8]) -> Option<([u8; 4], usize, &[u8])> {
    let name = read(data, 0)?;
    let length = usize::try_from(u32::from_le_bytes(read(data, 4)?)).ok()?;
    Some((name, length, data.get(..length.checked_add(8 + length % 2)?)?))
}

fn set_riff_length(chunk: &mut [u8]) -> Option<()> {
    let length = u32::try_from(chunk.len().checked_sub(8)?).ok()?;
    chunk.get_mut(4..8)?.copy_from_slice(&length.to_le_bytes());
    Some(())
}

/// An animation frame with only its picture chunks.
fn webp_frame(length: usize, chunk: &[u8]) -> Option<Vec<u8>> {
    // The name, the length and the 16 bytes that place the frame.
    let mut out = chunk.get(..24)?.to_vec();
    let mut rest = chunk.get(24..length.checked_add(8)?)?;
    while !rest.is_empty() {
        let (name, _, inner) = riff_chunk(rest)?;
        if matches!(&name, b"ALPH" | b"VP8 " | b"VP8L") {
            out.extend_from_slice(inner);
        }
        rest = rest.get(inner.len()..)?;
    }
    set_riff_length(&mut out)?;
    Some(out)
}

fn webp(bytes: &[u8]) -> Option<Vec<u8>> {
    let size = usize::try_from(u32::from_le_bytes(read(bytes, 4)?)).ok()?;
    let mut rest = span(bytes, 8, size)?.strip_prefix(b"WEBP")?;
    let mut out = b"RIFF\0\0\0\0WEBP".to_vec();
    while !rest.is_empty() {
        let (name, length, chunk) = riff_chunk(rest)?;
        match &name {
            b"VP8X" => {
                let start = out.len();
                out.extend_from_slice(chunk);
                // The flags that announce EXIF and XMP.
                *out.get_mut(start + 8)? &= !0x0C;
            }
            b"VP8 " | b"VP8L" | b"ALPH" | b"ANIM" | b"ICCP" => out.extend_from_slice(chunk),
            b"ANMF" => out.extend(webp_frame(length, chunk)?),
            _ => {}
        }
        rest = rest.get(chunk.len()..)?;
    }
    set_riff_length(&mut out)?;
    Some(out)
}

/// Past the closing zero of the data blocks that start at `at`.
fn blocks_end(bytes: &[u8], mut at: usize) -> Option<usize> {
    loop {
        let length = usize::from(*bytes.get(at)?);
        at += 1 + length;
        if length == 0 {
            return Some(at);
        }
    }
}

fn colour_table(packed: u8) -> usize {
    if packed & 0x80 == 0 { 0 } else { 3 << ((packed & 7) + 1) }
}

fn gif(bytes: &[u8]) -> Option<Vec<u8>> {
    let mut at = 13 + colour_table(*bytes.get(10)?);
    let mut out = bytes.get(..at)?.to_vec();
    loop {
        let (end, keep) = match *bytes.get(at)? {
            0x3B => {
                out.push(0x3B);
                return Some(out);
            }
            // An image: its descriptor, its own colours, the code size and the data.
            0x2C => (blocks_end(bytes, at + 11 + colour_table(*bytes.get(at + 9)?))?, true),
            // Of the extensions only graphic control, plain text and the two that say how often to play stay.
            0x21 => {
                let label = *bytes.get(at + 1)?;
                let looping =
                    label == 0xFF && matches!(span(bytes, at + 2, 12), Some(b"\x0bNETSCAPE2.0" | b"\x0bANIMEXTS1.0"));
                (blocks_end(bytes, at + 2)?, matches!(label, 0xF9 | 0x01) || looping)
            }
            _ => return None,
        };
        if keep {
            out.extend_from_slice(bytes.get(at..end)?);
        }
        at = end;
    }
}
