//! Pages that are scans: a new page from what `scan` made of one, and its words under the picture, where nobody sees
//! them and search, copy and the hiding of words find them.

use crate::copy::{Pixels, save_jpeg};
use crate::doc::{Doc, packed};
use crate::object::{Dict, Id, Obj, Stream, numbers, write_real};
use crate::scan::Sheet;
use std::fmt::Write as _;
use std::sync::Arc;

/// A document without a page yet.
#[must_use]
pub fn empty() -> Vec<u8> {
    let mut out = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n".to_vec();
    let first = out.len();
    out.extend_from_slice(b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    let second = out.len();
    out.extend_from_slice(b"2 0 obj\n<< /Type /Pages /Kids [] /Count 0 >>\nendobj\n");
    let table = out.len();
    out.extend_from_slice(
        format!("xref\n0 3\n0000000000 65535 f \n{first:010} 00000 n \n{second:010} 00000 n \ntrailer\n<< /Size 3 /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n").as_bytes(),
    );
    out
}

/// The picture of a page as the file holds it, small.
pub struct Held {
    dict: Dict,
    data: Vec<u8>,
}

impl Held {
    /// What kind of picture it is, and its bytes: `told` makes one of them again, in another process.
    #[must_use]
    pub fn tell(&self) -> (u32, &[u8]) {
        let kind = if self.dict.is("Filter", "FlateDecode") {
            3
        } else if self.dict.is("ColorSpace", "DeviceGray") {
            1
        } else {
            2
        };
        (kind, &self.data)
    }

    #[must_use]
    pub fn told(kind: u32, width: u32, height: u32, data: Vec<u8>) -> Option<Self> {
        if width == 0 || height == 0 {
            return None;
        }
        let dict = Dict::new().with("Type", "XObject").with("Subtype", "Image").with("Width", width).with("Height", height);
        let dict = match kind {
            1 => dict.with("ColorSpace", "DeviceGray").with("BitsPerComponent", 8).with("Filter", "DCTDecode"),
            2 => dict.with("ColorSpace", "DeviceRGB").with("BitsPerComponent", 8).with("Filter", "DCTDecode"),
            3 => {
                let parms = Dict::new().with("Predictor", 15).with("Colors", 1).with("BitsPerComponent", 4).with("Columns", width);
                dict.with("ColorSpace", "DeviceGray").with("BitsPerComponent", 4).with("Filter", "FlateDecode").with("DecodeParms", parms)
            }
            _ => return None,
        };
        Some(Self { dict, data })
    }
}

/// Packs a page's picture: gray text in 16 shades without loss, or as a JPEG, whichever is smaller.
#[must_use]
pub fn held(sheet: &Sheet) -> Option<Held> {
    // Text keeps clean edges at this; on a page of white, more adds only bytes.
    const QUALITY: u8 = 82;
    let (w, h) = (sheet.width, sheet.height);
    let channels = if sheet.gray { 1 } else { 3 };
    if w == 0 || h == 0 || sheet.pixels.len() != w * h * channels {
        return None;
    }
    let told = |kind, data| Held::told(kind, u32::try_from(w).ok()?, u32::try_from(h).ok()?, data);
    let photo = save_jpeg(&Pixels { width: w, height: h, channels, data: sheet.pixels.clone() }, QUALITY)?;
    if !sheet.gray {
        return told(2, photo);
    }
    let shades = shades(sheet);
    if shades.is_empty() || shades.len() >= photo.len() { told(1, photo) } else { told(3, shades) }
}

/// Sixteen shades, each row told as what differs from the one above.
fn shades(sheet: &Sheet) -> Vec<u8> {
    use std::io::Write as _;
    let row = sheet.width.div_ceil(2);
    let mut above = vec![0_u8; row];
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::new(6));
    let mut line = Vec::with_capacity(row + 1);
    for pixels in sheet.pixels.chunks_exact(sheet.width) {
        line.clear();
        line.push(2);
        for (pair, above) in pixels.chunks(2).zip(&mut above) {
            let four = |v: u8| ((u16::from(v) + 8) / 17).min(15) as u8;
            let now = four(pair[0]) << 4 | pair.get(1).map_or(15, |&v| four(v));
            line.push(now.wrapping_sub(*above));
            *above = now;
        }
        if z.write_all(&line).is_err() {
            return Vec::new();
        }
    }
    z.finish().unwrap_or_default()
}

/// A word of a scan: what it says, and its corners in pixels of the page's picture, clockwise from the top left.
#[derive(Clone, Debug, PartialEq)]
pub struct Word {
    pub text: String,
    pub at: [(f64, f64); 4],
}

/// What a page becomes.
pub struct New {
    /// `None`: its picture stays, and it only gets words.
    pub picture: Option<Held>,
    /// The size of the page in points, which stands upright; without a new picture, of the part of it that the words are on.
    pub size: (f64, f64),
    /// Where that part begins on the page as it shows, from its top left.
    pub corner: (f64, f64),
    /// Pixels across and down that the places of the words are told in.
    pub pixels: (usize, usize),
    pub words: Vec<Word>,
}

/// Gives pages their new pictures and words, as one edit. False when no page of these is left.
pub fn renew(doc: &mut Doc, new: Vec<(Id, New)>) -> bool {
    let pages = doc.pages();
    let mut touched = Vec::new();
    let mut font = None;
    for (id, new) in new {
        let Some(at) = pages.iter().position(|p| p.id == id) else { continue };
        let page = pages[at];
        let mut resources = Dict::new();
        let mut content = Vec::new();
        if let Some(Held { dict, data }) = new.picture {
            let picture = doc.add(Stream { dict, data: Some(Arc::new(data)) });
            resources.set("XObject", Dict::new().with("Picture", Obj::Ref(picture)));
            content.extend_from_slice(b"q ");
            for v in [new.size.0, 0.0, 0.0, new.size.1, 0.0, 0.0] {
                write_real(v, &mut content);
                content.push(b' ');
            }
            content.extend_from_slice(b"cm /Picture Do Q\n");
        }
        let said = said(&new.words, new.size, new.pixels);
        if !said.is_empty() {
            let font = *font.get_or_insert_with(|| blind(doc));
            resources.set("Font", Dict::new().with("Read", Obj::Ref(font)));
        }
        if resources.has("XObject") {
            content.extend_from_slice(&said);
            let content = doc.add(packed(Dict::new(), content));
            doc.change(id, |d| {
                for key in ["CropBox", "TrimBox", "BleedBox", "ArtBox", "Rotate", "Group", "Thumb", "StructParents"] {
                    d.remove(key);
                }
                d.set("MediaBox", numbers(&[0.0, 0.0, new.size.0, new.size.1]));
                d.set("Resources", resources);
                d.set("Contents", Obj::Ref(content));
                d.set("Rotate", 0);
            });
        } else if !said.is_empty() {
            // Over what is there: the page's own matrix undone first, then its turn and its corner.
            let before = doc.add(packed(Dict::new(), b"q\n".to_vec()));
            let mut after = b"Q q ".to_vec();
            let place = |x: f64, y: f64| page.to_page(new.corner.0 + x, new.corner.1 + new.size.1 - y);
            let (o, x, y) = (place(0.0, 0.0), place(1.0, 0.0), place(0.0, 1.0));
            for v in [x.0 - o.0, x.1 - o.1, y.0 - o.0, y.1 - o.1, o.0, o.1] {
                write_real(v, &mut after);
                after.push(b' ');
            }
            after.extend_from_slice(b"cm\n");
            after.extend_from_slice(&said);
            after.extend_from_slice(b"Q\n");
            let after = doc.add(packed(Dict::new(), after));
            let mut whole = crate::pages::on_its_own(doc, id);
            let mut own = doc.dict_at(&whole, "Resources");
            let mut fonts = doc.dict_at(&own, "Font");
            let mut name = String::from("Read");
            while fonts.has(&name) {
                name.push('x');
            }
            if name != "Read" {
                continue; // it was read before
            }
            if let Some(font) = font {
                fonts.set(&name, Obj::Ref(font));
            }
            own.set("Font", fonts);
            whole.set("Resources", own);
            let mut all = vec![Obj::Ref(before)];
            match whole.get("Contents") {
                Some(Obj::Array(parts)) => all.extend(parts.iter().cloned()),
                Some(one @ Obj::Ref(_)) => match doc.resolve(one) {
                    Obj::Array(parts) => all.extend(parts),
                    _ => all.push(one.clone()),
                },
                _ => {}
            }
            all.push(Obj::Ref(after));
            whole.set("Contents", Obj::Array(all));
            doc.set(id, whole);
        } else {
            continue;
        }
        touched.extend(u32::try_from(at).ok());
    }
    if touched.is_empty() {
        doc.rollback();
        return false;
    }
    touched.sort_unstable();
    doc.commit(touched);
    true
}

/// Letters of scripts that run to the left.
#[must_use]
pub fn leftward(c: char) -> bool {
    matches!(u32::from(c), 0x590..=0x8ff | 0xfb1d..=0xfdff | 0xfe70..=0xfeff)
}

/// The words as text that is not drawn. Each letter is half as wide as the words are high, then spread to the word.
fn said(words: &[Word], size: (f64, f64), pixels: (usize, usize)) -> Vec<u8> {
    let mut out = Vec::new();
    let (sx, sy) = (size.0 / pixels.0.max(1) as f64, size.1 / pixels.1.max(1) as f64);
    for word in words {
        // Beyond the first 65,536 letters there are only rare ones; the font below has no place for them.
        let mut letters: Vec<u16> = word.text.trim().chars().filter(|c| !c.is_control()).filter_map(|c| u16::try_from(u32::from(c)).ok()).collect();
        if letters.is_empty() {
            continue;
        }
        if word.text.chars().any(leftward) {
            letters.reverse(); // readers take letters from left to right and turn these scripts round
        }
        let p = word.at.map(|(x, y)| (x * sx, size.1 - y * sy));
        let (long, high) = ((p[1].0 - p[0].0).hypot(p[1].1 - p[0].1), (p[3].0 - p[0].0).hypot(p[3].1 - p[0].1));
        if !(long > 0.1 && high > 0.1 && long.is_finite() && high.is_finite()) {
            continue;
        }
        let (cos, sin) = ((p[1].0 - p[0].0) / long, (p[1].1 - p[0].1) / long);
        // The letters stand a fifth of their height above the foot of the word.
        let (x, y) = (p[3].0 + (p[0].0 - p[3].0) * 0.2, p[3].1 + (p[0].1 - p[3].1) * 0.2);
        if out.is_empty() {
            out.extend_from_slice(b"BT 3 Tr\n");
        }
        out.extend_from_slice(b"/Read ");
        write_real(high, &mut out);
        out.extend_from_slice(b" Tf ");
        write_real(long / (letters.len() as f64 * high * 0.5) * 100.0, &mut out);
        out.extend_from_slice(b" Tz ");
        for v in [cos, sin, -sin, cos, x, y] {
            write_real(v, &mut out);
            out.push(b' ');
        }
        let mut hex = String::with_capacity(letters.len() * 4);
        for l in letters {
            let _ = write!(hex, "{l:04x}");
        }
        out.extend_from_slice(format!("Tm <{hex}> Tj\n").as_bytes());
    }
    if !out.is_empty() {
        out.extend_from_slice(b"ET\n");
    }
    out
}

/// A font whose letters are all empty: it only says which letter stands where.
fn blind(doc: &mut Doc) -> Id {
    let file = no_glyphs();
    let length = i64::try_from(file.len()).unwrap_or(0);
    let file = doc.add(packed(Dict::new().with("Length1", length), file));
    let descriptor = doc.add(
        Dict::new()
            .with("Type", "FontDescriptor")
            .with("FontName", "Read")
            .with("Flags", 4)
            .with("FontBBox", numbers(&[0.0, -200.0, 500.0, 800.0]))
            .with("ItalicAngle", 0)
            .with("Ascent", 800)
            .with("Descent", -200)
            .with("CapHeight", 800)
            .with("StemV", 80)
            .with("FontFile2", Obj::Ref(file)),
    );
    let glyphs = doc.add(packed(Dict::new(), [0, 1].repeat(65536)));
    let system = Dict::new().with("Registry", Obj::text("Adobe")).with("Ordering", Obj::text("Identity")).with("Supplement", 0);
    let letters = doc.add(
        Dict::new()
            .with("Type", "Font")
            .with("Subtype", "CIDFontType2")
            .with("BaseFont", "Read")
            .with("CIDSystemInfo", system)
            .with("FontDescriptor", Obj::Ref(descriptor))
            .with("DW", 500)
            .with("CIDToGIDMap", Obj::Ref(glyphs)),
    );
    // A range may not go past what the last byte counts.
    let mut map = String::from(
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n\
         /CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n",
    );
    let rows: Vec<u32> = (0..256).collect();
    for some in rows.chunks(100) {
        let _ = writeln!(map, "{} beginbfrange", some.len());
        for r in some {
            let _ = writeln!(map, "<{r:02X}00> <{r:02X}FF> <{r:02X}00>");
        }
        map.push_str("endbfrange\n");
    }
    map.push_str("endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
    let map = doc.add(packed(Dict::new(), map.into_bytes()));
    doc.add(
        Dict::new()
            .with("Type", "Font")
            .with("Subtype", "Type0")
            .with("BaseFont", "Read")
            .with("Encoding", "Identity-H")
            .with("DescendantFonts", Obj::Array(vec![Obj::Ref(letters)]))
            .with("ToUnicode", Obj::Ref(map)),
    )
}

/// A TrueType file with two empty glyphs, half as wide as they are high.
fn no_glyphs() -> Vec<u8> {
    let be = |all: &[i32]| all.iter().flat_map(|&v| (v as u16).to_be_bytes()).collect::<Vec<u8>>();
    let head = {
        let mut t = vec![0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0x5f, 0x0f, 0x3c, 0xf5];
        t.extend(be(&[0, 1000]));
        t.extend([0; 16]); // when it was made
        t.extend(be(&[0, -200, 500, 800, 0, 8, 2, 0, 0]));
        t
    };
    let hhea = {
        let mut t = vec![0, 1, 0, 0];
        t.extend(be(&[800, -200, 0, 500, 0, 0, 500, 1, 0, 0, 0, 0, 0, 0, 0, 2]));
        t
    };
    let maxp = {
        let mut t = vec![0, 1, 0, 0];
        t.extend(be(&[2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0]));
        t
    };
    let tables: [(&[u8; 4], Vec<u8>); 6] =
        [(b"glyf", vec![0; 4]), (b"head", head), (b"hhea", hhea), (b"hmtx", be(&[500, 0, 500, 0])), (b"loca", be(&[0, 0, 0])), (b"maxp", maxp)];
    let sum = |t: &[u8]| t.chunks(4).fold(0_u32, |s, c| s.wrapping_add(u32::from_be_bytes(std::array::from_fn(|i| c.get(i).copied().unwrap_or(0)))));
    let mut out = vec![0, 1, 0, 0];
    out.extend(be(&[6, 64, 2, 32]));
    let mut at = 12 + 16 * tables.len();
    let mut body = Vec::new();
    for (name, table) in &tables {
        out.extend_from_slice(*name);
        for v in [sum(table), at as u32, table.len() as u32] {
            out.extend_from_slice(&v.to_be_bytes());
        }
        body.extend_from_slice(table);
        body.resize(body.len().next_multiple_of(4), 0);
        at = 12 + 16 * tables.len() + body.len();
    }
    out.extend(body);
    let all = 0xb1b0_afba_u32.wrapping_sub(sum(&out));
    let head = 12 + 16 * tables.len() + 4 + 8;
    out[head..head + 4].copy_from_slice(&all.to_be_bytes());
    out
}
