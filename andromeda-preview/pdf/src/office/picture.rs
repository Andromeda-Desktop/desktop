//! Pictures of pages on their way into an Office file: as the PDF has them where that can be, painted where not.

use crate::copy::{jpeg, many_colors_in};
use crate::doc::Doc;
use crate::office::docx::{Links, anchor};
use crate::office::xml::emu;
use crate::office::zip::Zip;
use crate::office::{Painted, Painter, Read};
use crate::qpdf::Decode;
use std::io::Write as _;

/// Pixels to a point: 200 to the inch, enough to print.
const SHARP: f64 = 200.0 / 72.0;
const MOST: f64 = 4000.0;

pub struct Pictures<'a> {
    doc: &'a Doc,
    read: &'a Read,
    painter: &'a mut dyn Painter,
    ready: Option<bool>,
    count: usize,
}

/// An RGB picture as a PNG.
#[must_use]
pub fn png(width: usize, height: usize, rgb: &[u8]) -> Option<Vec<u8>> {
    let row = width * 3;
    let mut raw = Vec::with_capacity((row + 1) * height);
    let zero = vec![0; row];
    for y in 0..height {
        // Each row as the difference to the one above it: what repeats down the picture becomes nothing.
        let above = if y == 0 { &zero[..] } else { rgb.get((y - 1) * row..y * row)? };
        raw.push(2);
        raw.extend(rgb.get(y * row..(y + 1) * row)?.iter().zip(above).map(|(a, b)| a.wrapping_sub(*b)));
    }
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::new(6));
    z.write_all(&raw).ok()?;
    let data = z.finish().ok()?;
    let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut part = |name: &[u8], body: &[u8]| {
        out.extend_from_slice(&u32::try_from(body.len()).unwrap_or(0).to_be_bytes());
        let mut crc = flate2::Crc::new();
        crc.update(name);
        crc.update(body);
        out.extend_from_slice(name);
        out.extend_from_slice(body);
        out.extend_from_slice(&crc.sum().to_be_bytes());
    };
    let mut head = Vec::new();
    head.extend_from_slice(&u32::try_from(width).ok()?.to_be_bytes());
    head.extend_from_slice(&u32::try_from(height).ok()?.to_be_bytes());
    head.extend_from_slice(&[8, 2, 0, 0, 0]);
    part(b"IHDR", &head);
    part(b"IDAT", &data);
    part(b"IEND", b"");
    Some(out)
}

/// Pictures show all that is drawn in their place, so boxes and lines around them lie below.
const ABOVE: usize = 1_000_000;

impl<'a> Pictures<'a> {
    pub fn new(doc: &'a Doc, read: &'a Read, painter: &'a mut dyn Painter) -> Self {
        Self { doc, read, painter, ready: None, count: 0 }
    }

    /// The picture's bytes and what kind of file they are.
    pub fn bytes(&mut self, page: usize, index: usize) -> Option<(Vec<u8>, &'static str)> {
        let shown = &self.read.sheets[page].pictures[index];
        if let Some(own) = shown.source.filter(|_| !shown.ground).and_then(|id| self.own(id)) {
            return Some((own, "jpeg"));
        }
        let ready = *self.ready.get_or_insert_with(|| {
            let bytes = self.read.rest.clone().unwrap_or_else(|| self.doc.current().as_ref().to_vec());
            self.painter.open(bytes)
        });
        if !ready {
            return None;
        }
        let a = shown.area;
        let long = (a[2] - a[0]).max(a[3] - a[1]).max(1.0);
        let Painted { width, height, pixels } = self.painter.paint(self.read.pages[page], a, SHARP.min(MOST / long))?;
        let rgb: Vec<u8> = pixels.chunks_exact(4).flat_map(|p| [p[2], p[1], p[0]]).collect();
        if width * height > 4096 && many_colors_in(width, height, &rgb) {
            Some((jpeg(width, height, rgb, 88)?, "jpeg"))
        } else {
            Some((png(width, height, &rgb)?, "png"))
        }
    }

    /// A photo as the file keeps it, when every program reads it the same way.
    fn own(&self, id: crate::Id) -> Option<Vec<u8>> {
        let object = self.doc.get(id);
        let d = object.dict()?;
        let filter = self.doc.at(d, "Filter");
        let alone = filter.name() == Some(b"DCTDecode") || filter.array().is_some_and(|f| f.len() == 1 && self.doc.resolve(&f[0]).name() == Some(b"DCTDecode"));
        let color = self.doc.at(d, "ColorSpace");
        let usual = matches!(color.name(), Some(b"DeviceRGB" | b"DeviceGray"))
            || color.array().is_some_and(|c| {
                c.first().is_some_and(|k| self.doc.resolve(k).name() == Some(b"ICCBased"))
                    && c.get(1).is_some_and(|k| self.doc.resolve(k).dict().is_some_and(|d| matches!(self.doc.at(d, "N").int(), Some(1 | 3))))
            });
        if !alone || !usual || d.has("SMask") || d.has("Mask") || d.has("Decode") {
            return None;
        }
        self.doc.data(id, Decode::None).filter(|b| b.starts_with(b"\xff\xd8"))
    }

    fn part(&mut self, page: usize, index: usize, links: &mut Links, zip: &mut Zip) -> Option<(usize, usize, [i64; 2])> {
        let (bytes, kind) = self.bytes(page, index)?;
        self.count += 1;
        let name = format!("media/picture{}.{kind}", self.count);
        zip.add(&format!("word/{name}"), &bytes);
        let a = self.read.sheets[page].pictures[index].area;
        Some((links.add("image", &name, false), self.count, [emu(a[2] - a[0]).max(1), emu(a[3] - a[1]).max(1)]))
    }

    fn graphic(link: usize, n: usize, [w, h]: [i64; 2]) -> String {
        format!(
            "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:pic><pic:nvPicPr><pic:cNvPr id=\"{n}\" name=\"Picture {n}\"/><pic:cNvPicPr/></pic:nvPicPr>\
            <pic:blipFill><a:blip r:embed=\"rId{link}\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"{w}\" cy=\"{h}\"/></a:xfrm>\
            <a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic>"
        )
    }

    /// In the line of the text.
    pub fn inline(&mut self, page: usize, index: usize, links: &mut Links, zip: &mut Zip) -> Option<String> {
        let (link, n, size) = self.part(page, index, links, zip)?;
        Some(format!(
            "<w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent cx=\"{}\" cy=\"{}\"/><wp:docPr id=\"{n}\" name=\"Picture {n}\"/><wp:cNvGraphicFramePr/>{}</wp:inline></w:drawing>",
            size[0], size[1], Self::graphic(link, n, size)
        ))
    }

    /// Behind the text, at its place on the page.
    pub fn behind(&mut self, page: usize, index: usize, links: &mut Links, zip: &mut Zip) -> Option<String> {
        let (link, n, size) = self.part(page, index, links, zip)?;
        let a = self.read.sheets[page].pictures[index].area;
        Some(format!(
            "<w:drawing>{}<wp:extent cx=\"{}\" cy=\"{}\"/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/><wp:wrapNone/><wp:docPr id=\"{n}\" name=\"Picture {n}\"/><wp:cNvGraphicFramePr/>{}</wp:anchor></w:drawing>",
            anchor(ABOVE + n, a[0], a[1]), size[0], size[1], Self::graphic(link, n, size)
        ))
    }
}
