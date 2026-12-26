//! What "Save a copy" does to a document: smaller pictures, and nothing in it that the page does not show.

use crate::doc::{Doc, packed};
use crate::object::{Dict, Id, Obj, Stream};
use crate::placed;
use crate::qpdf::Decode;
use fast_image_resize as fir;
use std::collections::BTreeMap;
use std::sync::Arc;

/// How small pictures get.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Shrink {
    /// Dots to an inch a picture keeps at the size it shows.
    pub dots: f64,
    /// JPEG quality, 1 to 100.
    pub quality: u8,
}

impl Shrink {
    /// For a place on the slider from 0 (smaller) to 100 (sharper).
    #[must_use]
    pub fn at(sharp: u8) -> Self {
        let t = f64::from(sharp.min(100)) / 100.0;
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        Self { dots: 72.0 + 228.0 * t * t.sqrt(), quality: (38.0 + 50.0 * t).round() as u8 }
    }
}

/// Pictures below this many bytes are left alone.
const SMALL: usize = 4 << 10;
/// The most pixels a picture may have to be opened.
const MOST: usize = 160_000_000;

pub(crate) struct Pixels {
    pub width: usize,
    pub height: usize,
    /// Channels: 1, 3 or 4, 8 bits each.
    pub channels: usize,
    pub data: Vec<u8>,
}

/// Makes the document's pictures smaller, as one edit. Returns how many changed.
pub fn shrink(doc: &mut Doc, how: Shrink) -> usize {
    let mut shown: BTreeMap<Id, (f64, f64)> = placed::places(doc).into_iter().map(|(id, p)| (id, p.size)).collect();
    // How a picture fades at its edges is a picture of its own.
    for (id, size) in shown.clone() {
        if let Some(cover) = doc.get(id).dict().and_then(|d| d.get("SMask").and_then(Obj::id)) {
            shown.entry(cover).or_insert(size);
        }
    }
    let mut count = 0;
    let threads = std::thread::available_parallelism().map_or(1, usize::from).min(4);
    let ids: Vec<(Id, (f64, f64))> = shown.into_iter().collect();
    // A few at a time: opened, a large photo takes a hundred megabytes.
    for some in ids.chunks(threads) {
        let jobs: Vec<(Id, Job)> = some.iter().filter_map(|(id, size)| Some((*id, Job::read(doc, *id, *size)?))).collect();
        let made: Vec<(Id, Option<(Dict, Vec<u8>)>)> = std::thread::scope(|s| {
            let running: Vec<_> = jobs.into_iter().map(|(id, job)| (id, s.spawn(move || job.run(how)))).collect();
            running.into_iter().map(|(id, thread)| (id, thread.join().unwrap_or(None))).collect()
        });
        for (id, made) in made {
            if let Some((dict, data)) = made {
                doc.set(id, Stream { dict, data: Some(Arc::new(data)) });
                count += 1;
            }
        }
    }
    let pages = (0..u32::try_from(doc.pages().len()).unwrap_or(0)).collect();
    doc.commit(pages);
    count
}

/// The picture where a change of size shows best: the page it is on and its box there.
#[must_use]
pub fn largest(doc: &Doc) -> Option<placed::Place> {
    let pixels = |id: Id| {
        let object = doc.get(id);
        let side = |key: &str| object.dict().and_then(|d| doc.at(d, key).int()).unwrap_or(0);
        side("Width").saturating_mul(side("Height"))
    };
    placed::places(doc)
        .into_iter()
        .filter(|(id, p)| Job::read(doc, *id, p.size).is_some())
        .max_by_key(|(id, _)| (pixels(*id), std::cmp::Reverse(*id)))
        .map(|(_, p)| p)
}

/// The filters of a stream, by name.
pub(crate) fn filters(doc: &Doc, dict: &Dict) -> Vec<Vec<u8>> {
    match doc.at(dict, "Filter") {
        Obj::Name(n) => vec![n],
        Obj::Array(items) => items.iter().filter_map(|v| doc.resolve(v).name().map(<[u8]>::to_vec)).collect(),
        _ => Vec::new(),
    }
}

/// A picture stored as a JPEG, out of the codings round it: some programs write every stream as plain letters.
pub(crate) fn as_jpeg(doc: &Doc, id: Id, dict: &Dict) -> Option<Vec<u8>> {
    let kinds = filters(doc, dict);
    let (last, round) = kinds.split_last()?;
    if last != b"DCTDecode" {
        return None;
    }
    let mut data = doc.data(id, Decode::None)?;
    for kind in round {
        data = match kind.as_slice() {
            b"FlateDecode" => crate::doc::inflate(&data)?,
            b"ASCII85Decode" => letters_85(&data)?,
            b"ASCIIHexDecode" => letters_16(&data)?,
            _ => return None,
        };
    }
    data.starts_with(&[0xff, 0xd8]).then_some(data)
}

fn letters_85(text: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(text.len() / 5 * 4);
    let mut group = [0_u32; 5];
    let mut full = 0;
    let mut put = |group: &[u32; 5], bytes: usize| -> Option<()> {
        let mut value = 0_u32;
        for digit in group {
            value = value.checked_mul(85)?.checked_add(*digit)?;
        }
        out.extend_from_slice(&value.to_be_bytes()[..bytes]);
        Some(())
    };
    for byte in text.strip_prefix(b"<~").unwrap_or(text) {
        match byte {
            b'~' => break,
            b'z' if full == 0 => put(&[0; 5], 4)?,
            b'!'..=b'u' => {
                group[full] = u32::from(byte - b'!');
                full += 1;
                if full == 5 {
                    put(&group, 4)?;
                    full = 0;
                }
            }
            0 | b'\t' | b'\n' | 0x0c | b'\r' | b' ' => {}
            _ => return None,
        }
    }
    if full > 1 {
        group[full..].fill(84);
        put(&group, full - 1)?;
    }
    Some(out)
}

fn letters_16(text: &[u8]) -> Option<Vec<u8>> {
    let mut digits = Vec::with_capacity(text.len());
    for byte in text.iter().take_while(|byte| **byte != b'>').filter(|byte| !byte.is_ascii_whitespace() && **byte != 0) {
        digits.push(u8::try_from(char::from(*byte).to_digit(16)?).ok()?);
    }
    Some(digits.chunks(2).map(|pair| pair[0] << 4 | pair.get(1).copied().unwrap_or(0)).collect())
}

/// How many channels a colour space has, when each is a plain amount of ink or light.
pub(crate) fn channels(doc: &Doc, space: &Obj) -> Option<usize> {
    let space = doc.resolve(space);
    let name = match &space {
        Obj::Name(n) => n.clone(),
        Obj::Array(items) => doc.resolve(items.first()?).name()?.to_vec(),
        _ => return None,
    };
    match name.as_slice() {
        b"DeviceGray" | b"CalGray" | b"G" => Some(1),
        b"DeviceRGB" | b"CalRGB" | b"RGB" => Some(3),
        b"DeviceCMYK" | b"CMYK" => Some(4),
        b"ICCBased" => {
            let profile = doc.resolve(space.array()?.get(1)?);
            doc.at(profile.dict()?, "N").int().and_then(|n| usize::try_from(n).ok()).filter(|n| matches!(n, 1 | 3 | 4))
        }
        _ => None,
    }
}

/// A picture to make smaller, with everything that takes: it goes to a thread of its own.
struct Job {
    dict: Dict,
    size: (f64, f64),
    side: (usize, usize),
    channels: usize,
    /// The bytes in the file, and whether they are a JPEG; else `plain` holds the pixels.
    old: usize,
    photo: bool,
    /// How it fades: its parts can count on the colours under them.
    matte: bool,
    plain: Vec<u8>,
}

impl Job {
    fn read(doc: &Doc, id: Id, size: (f64, f64)) -> Option<Self> {
        let object = doc.get(id);
        let dict = object.dict()?;
        let side = |key: &str| doc.at(dict, key).int().and_then(|v| usize::try_from(v).ok()).filter(|v| *v > 0);
        let side = (side("Width")?, side("Height")?);
        if side.0.checked_mul(side.1)? > MOST || doc.at(dict, "BitsPerComponent").int() != Some(8) || dict.has("Mask") {
            return None;
        }
        let raw = doc.data(id, Decode::None)?;
        if raw.len() < SMALL {
            return None;
        }
        let channels = channels(doc, dict.get("ColorSpace")?)?;
        let kinds = filters(doc, dict);
        let old = raw.len();
        let photo = kinds.last().is_some_and(|k| k == b"DCTDecode");
        let general = |k: &Vec<u8>| matches!(k.as_slice(), b"FlateDecode" | b"LZWDecode" | b"ASCII85Decode" | b"ASCIIHexDecode");
        let plain = if photo {
            as_jpeg(doc, id, dict)?
        } else if kinds.iter().all(general) {
            doc.data(id, Decode::General).filter(|d| d.len() >= side.0 * side.1 * channels)?
        } else {
            return None;
        };
        Some(Self { dict: dict.clone(), size, side, channels, old, photo, matte: dict.has("Matte"), plain })
    }

    fn run(self, how: Shrink) -> Option<(Dict, Vec<u8>)> {
        let pixels = if self.photo {
            open_jpeg(&self.plain, self.channels)?
        } else {
            Pixels { width: self.side.0, height: self.side.1, channels: self.channels, data: self.plain }
        };
        let pixels = fit(pixels, self.size.0 / 72.0 * how.dots, self.size.1 / 72.0 * how.dots)?;
        let mut dict = self.dict;
        for key in ["Filter", "DecodeParms", "Length", "DL"] {
            dict.remove(key);
        }
        dict.set("Width", i64::try_from(pixels.width).ok()?);
        dict.set("Height", i64::try_from(pixels.height).ok()?);
        // Drawings and pictures of a screen have few colours and sharp edges: JPEG would smear them.
        let smooth = match pixels.channels {
            1 => !self.matte && is_photo_gray(&pixels),
            3 => many_colors(&pixels),
            _ => false,
        };
        let data = if self.photo || smooth {
            dict.set("Filter", "DCTDecode");
            save_jpeg(&pixels, how.quality)?
        } else {
            let made = packed(dict, pixels.data);
            dict = made.dict;
            Arc::try_unwrap(made.data?).ok()?
        };
        // Not worth a second loss for a tenth.
        (data.len() * 10 < self.old * 9).then_some((dict, data))
    }
}

pub(crate) fn open_jpeg(data: &[u8], channels: usize) -> Option<Pixels> {
    let mut decoder = jpeg_decoder::Decoder::new(data);
    let pixels = decoder.decode().ok()?;
    let info = decoder.info()?;
    let has = match info.pixel_format {
        jpeg_decoder::PixelFormat::L8 => 1,
        jpeg_decoder::PixelFormat::RGB24 => 3,
        jpeg_decoder::PixelFormat::CMYK32 => 4,
        jpeg_decoder::PixelFormat::L16 => return None,
    };
    // Four inks come from many programs in two opposite ways; those stay as they are.
    (has == channels && has != 4).then(|| Pixels { width: usize::from(info.width), height: usize::from(info.height), channels, data: pixels })
}

/// The picture at `w` x `h` pixels, or as it is when it has no more than that.
fn fit(p: Pixels, w: f64, h: f64) -> Option<Pixels> {
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
    let scale = (w / p.width as f64).max(h / p.height as f64);
    // A little too many pixels are not worth the blur.
    if scale > 0.85 || p.width < 16 || p.height < 16 {
        return Some(p);
    }
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
    let side = |v: usize| ((v as f64 * scale).round() as u32).max(8);
    let (nw, nh) = (side(p.width), side(p.height));
    let kind = match p.channels {
        1 => fir::PixelType::U8,
        3 => fir::PixelType::U8x3,
        _ => fir::PixelType::U8x4,
    };
    let mut data = p.data;
    data.truncate(p.width * p.height * p.channels);
    let from = fir::images::Image::from_vec_u8(u32::try_from(p.width).ok()?, u32::try_from(p.height).ok()?, data, kind).ok()?;
    let mut to = fir::images::Image::new(nw, nh, kind);
    let options = fir::ResizeOptions::new().resize_alg(fir::ResizeAlg::Convolution(fir::FilterType::CatmullRom)).use_alpha(false);
    fir::Resizer::new().resize(&from, &mut to, &options).ok()?;
    Some(Pixels { width: nw as usize, height: nh as usize, channels: p.channels, data: to.into_vec() })
}

/// Red, green and blue bytes as a JPEG.
#[must_use]
pub fn jpeg(width: usize, height: usize, rgb: Vec<u8>, quality: u8) -> Option<Vec<u8>> {
    save_jpeg(&Pixels { width, height, channels: 3, data: rgb }, quality)
}

pub(crate) fn save_jpeg(p: &Pixels, quality: u8) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    let mut encoder = jpeg_encoder::Encoder::new(&mut out, quality);
    encoder.set_progressive(true);
    encoder.set_optimized_huffman_tables(true);
    if quality >= 80 {
        encoder.set_sampling_factor(jpeg_encoder::SamplingFactor::F_1_1);
    } else {
        encoder.set_sampling_factor(jpeg_encoder::SamplingFactor::F_2_2);
    }
    let kind = if p.channels == 1 { jpeg_encoder::ColorType::Luma } else { jpeg_encoder::ColorType::Rgb };
    encoder.encode(&p.data, u16::try_from(p.width).ok()?, u16::try_from(p.height).ok()?, kind).ok()?;
    Some(out)
}

pub(crate) fn many_colors_in(width: usize, height: usize, rgb: &[u8]) -> bool {
    width * height > 0 && many_colors(&Pixels { width, height, channels: 3, data: rgb.to_vec() })
}

pub(crate) fn looks_like_photo(p: &Pixels) -> bool {
    match p.channels {
        1 => is_photo_gray(p),
        3 => many_colors(p),
        _ => false,
    }
}

/// A photo has a new colour nearly everywhere one looks.
fn many_colors(p: &Pixels) -> bool {
    let count = p.width * p.height;
    let step = (count / 8192).max(1);
    let mut seen = std::collections::HashSet::new();
    let mut looked = 0;
    for i in (0..count).step_by(step) {
        let at = i * p.channels;
        seen.insert(&p.data[at..at + p.channels]);
        looked += 1;
    }
    seen.len() * 5 > looked
}

/// Grey has 256 values: a photo uses many of them, and few of its pixels are pure black or white.
fn is_photo_gray(p: &Pixels) -> bool {
    let mut uses = [0usize; 256];
    for v in &p.data {
        uses[usize::from(*v)] += 1;
    }
    let ends = uses[0] + uses[255];
    uses.iter().filter(|n| **n > 0).count() > 128 && ends * 4 < p.data.len()
}

/// What a file says beside its pages.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Details {
    pub author: Option<String>,
    /// The program that made it, its dates, its title.
    pub about: bool,
    pub older_versions: usize,
    /// Photos that say where or with what they were taken.
    pub photos: usize,
    /// Files inside the file.
    pub attached: usize,
    pub scripts: bool,
}

impl Details {
    #[must_use]
    pub fn any(&self) -> bool {
        *self != Self::default()
    }
}

/// Finds what [`clean`] would take out.
#[must_use]
pub fn details(doc: &Doc) -> Details {
    let info = doc.dict_at(doc.trailer(), "Info");
    let root = doc.root();
    let names = doc.dict_at(&root, "Names");
    let mut out = Details {
        author: doc.text_at(&info, "Author").map(|a| a.trim().to_owned()).filter(|a| !a.is_empty()),
        about: !info.0.is_empty() || root.has("Metadata"),
        older_versions: doc.older_versions(),
        scripts: names.has("JavaScript") || doc.dict_at(&root, "OpenAction").is("S", "JavaScript"),
        ..Details::default()
    };
    for id in doc.ids() {
        let object = doc.get(id);
        let Some(dict) = object.dict() else { continue };
        if dict.is("Type", "Filespec") && dict.has("EF") {
            out.attached += 1;
        }
        if matches!(object, Obj::Stream(_))
            && as_jpeg(doc, id, dict).is_some_and(|d| plain_jpeg(&d).is_some_and(|(_, told)| told))
        {
            out.photos += 1;
        }
    }
    out
}

/// A JPEG without what cameras and programs wrote into it, and whether that said anything: `None` when nothing was there.
pub(crate) fn plain_jpeg(data: &[u8]) -> Option<(Vec<u8>, bool)> {
    if !data.starts_with(&[0xff, 0xd8]) {
        return None;
    }
    let mut out = data[..2].to_vec();
    let mut at = 2;
    let (mut cut, mut told) = (false, false);
    loop {
        let [0xff, kind] = *data.get(at..at + 2)? else { return None };
        if kind == 0xff {
            at += 1;
            continue;
        }
        if kind == 0xda {
            out.extend_from_slice(&data[at..]);
            break;
        }
        let len = usize::from(u16::from_be_bytes([*data.get(at + 2)?, *data.get(at + 3)?]));
        let part = data.get(at..at + 2 + len)?;
        // Exif, XMP, Photoshop's notes and comments. The colour profile (APP2) and the ink order (APP14) stay.
        if matches!(kind, 0xe1 | 0xed | 0xfe) {
            cut = true;
            told |= kind == 0xe1;
        } else {
            out.extend_from_slice(part);
        }
        at += 2 + len;
    }
    cut.then_some((out, told))
}

/// Takes out who made the file, when and with what, and everything else the pages do not show, as one edit.
/// Older versions go with the next full save.
pub fn clean(doc: &mut Doc) {
    // Some files name their page tree there by mistake.
    if let Some(info) = doc.trailer().get("Info").and_then(Obj::id)
        && doc.get(info).dict().is_some_and(|d| !d.has("Type") && !d.has("Kids"))
    {
        doc.set(info, Dict::new());
    }
    let root = doc.root_id();
    let names = doc.root().get("Names").cloned();
    doc.change(root, |d| {
        for key in ["Metadata", "PieceInfo", "OpenAction", "AA", "Collection"] {
            d.remove(key);
        }
    });
    let strip = |d: &mut Dict| {
        for key in ["JavaScript", "EmbeddedFiles"] {
            d.remove(key);
        }
    };
    match names {
        Some(Obj::Ref(id)) => doc.change(id, strip),
        Some(Obj::Dict(mut d)) => {
            strip(&mut d);
            doc.change(root, |r| r.set("Names", d));
        }
        _ => {}
    }
    for id in doc.ids().collect::<Vec<_>>() {
        let object = doc.get(id);
        let Some(dict) = object.dict() else { continue };
        let mark = dict.is("Type", "Annot") || (dict.has("Subtype") && dict.has("Rect"));
        let told = ["Metadata", "PieceInfo", "LastModified", "Thumb"].iter().any(|k| dict.has(k)) && id != root;
        let named = mark && !dict.is("Subtype", "Widget") && ["T", "M", "CreationDate", "NM"].iter().any(|k| dict.has(k));
        if told || named {
            doc.change(id, |d| {
                for key in ["Metadata", "PieceInfo", "LastModified", "Thumb"] {
                    d.remove(key);
                }
                if named {
                    for key in ["T", "M", "CreationDate", "NM"] {
                        d.remove(key);
                    }
                }
            });
        }
        if dict.is("Type", "Filespec") {
            doc.change(id, |d| drop(d.remove("EF")));
        }
        if matches!(object, Obj::Stream(_))
            && let Some((data, _)) = as_jpeg(doc, id, dict).and_then(|d| plain_jpeg(&d))
            && let Obj::Stream(mut stream) = doc.get(id)
        {
            if filters(doc, dict).len() > 1 {
                stream.dict.set("Filter", "DCTDecode");
                // What is left is about the JPEG alone.
                match doc.at(dict, "DecodeParms") {
                    Obj::Array(each) if each.last().is_some_and(|last| doc.resolve(last).dict().is_some()) => {
                        stream.dict.set("DecodeParms", each.last().cloned().unwrap_or_default());
                    }
                    _ => drop(stream.dict.remove("DecodeParms")),
                }
            }
            stream.data = Some(Arc::new(data));
            doc.set(id, stream);
        }
    }
    let pages = (0..u32::try_from(doc.pages().len()).unwrap_or(0)).collect();
    doc.commit(pages);
}
