//! Pictures of a document, decoded within a budget of memory: the header gives the format and the size, and what would
//! take more than the budget is refused before anything is allocated.

use std::borrow::Cow;
use std::io::Cursor;

use image::{DynamicImage, ImageDecoder, ImageFormat, ImageReader, Limits};

/// Why a picture isn't decoded.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refusal {
    /// A metafile, SVG or other bytes.
    NotAPicture,
    Unsupported(&'static str),
    TooLarge { width: u32, height: u32 },
    Broken(String),
}

impl std::fmt::Display for Refusal {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Refusal::NotAPicture => f.write_str("not a supported picture (PNG, JPEG, GIF, WebP, BMP or TIFF)"),
            Refusal::Unsupported(what) => f.write_str(what),
            Refusal::TooLarge { width, height } => write!(f, "the picture is too large ({width} × {height} pixels)"),
            Refusal::Broken(why) => write!(f, "the picture is damaged ({why})"),
        }
    }
}

impl std::error::Error for Refusal {}

fn broken(e: impl std::fmt::Display) -> Refusal {
    Refusal::Broken(e.to_string())
}

fn known(format: ImageFormat) -> Option<ImageFormat> {
    use ImageFormat::{Bmp, Gif, Jpeg, Png, Tiff, WebP};
    matches!(format, Png | Jpeg | Gif | WebP | Bmp | Tiff).then_some(format)
}

/// The decoder holds its output, and some of them a second copy or a JPEG's coefficients, beside it.
fn limits(side: u32, budget: u64) -> Limits {
    let mut limits = Limits::default();
    limits.max_image_width = Some(side);
    limits.max_image_height = Some(side);
    limits.max_alloc = Some(budget);
    limits
}

/// Encode `img` as PNG.
pub fn encode_png(img: &DynamicImage) -> Result<Vec<u8>, String> {
    encode_format(img, ImageFormat::Png)
}

/// Encode `img` in `format`.
pub fn encode_format(img: &DynamicImage, format: ImageFormat) -> Result<Vec<u8>, String> {
    let mut out = Cursor::new(Vec::new());
    img.write_to(&mut out, format).map_err(|e| e.to_string())?;
    Ok(out.into_inner())
}

/// Decode a picture from memory within [`crate::MAX_DECODED_BYTES`].
pub fn decode_memory(bytes: &[u8]) -> Result<DynamicImage, Refusal> {
    decode(bytes, crate::MAX_DECODED_BYTES)
}

/// Encode tightly-packed RGB8 pixels as JPEG at `quality` (1..=100).
pub fn encode_jpeg(rgb: &[u8], width: u32, height: u32, quality: u8) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    image::codecs::jpeg::JpegEncoder::new_with_quality(&mut out, quality.clamp(1, 100))
        .encode(rgb, width, height, image::ExtendedColorType::Rgb8)
        .map_err(|e| e.to_string())?;
    Ok(out)
}

/// `(width, height)` from the header.
pub fn dimensions(bytes: &[u8]) -> Option<(u32, u32)> {
    probe(bytes).ok().map(|p| (p.width, p.height))
}

/// The format, from the first bytes.
pub fn guess_format(bytes: &[u8]) -> Option<ImageFormat> {
    image::guess_format(bytes).ok().and_then(known)
}

/// Whether a picture's header says that it has transparency.
pub fn header_has_alpha(bytes: &[u8]) -> bool {
    probe(bytes).is_ok_and(|p| p.has_alpha())
}

/// What a picture's header says. Reading it allocates no pixels.
#[derive(Clone, Debug)]
pub struct Probe<'a> {
    bytes: Cow<'a, [u8]>,
    pub format: ImageFormat,
    pub width: u32,
    pub height: u32,
    peak: u64,
    alpha: bool,
}

/// Read a picture's header: PNG, JPEG, GIF, WebP, BMP or TIFF.
///
/// # Errors
/// `NotAPicture` for anything else, `Broken` for a header that can't be read or has no pixels, `TooLarge` for a size
/// past what can be counted.
pub fn probe(bytes: &[u8]) -> Result<Probe<'_>, Refusal> {
    read_header(Cow::Borrowed(bytes), guess_format(bytes).ok_or(Refusal::NotAPicture)?)
}

fn read_header(bytes: Cow<'_, [u8]>, format: ImageFormat) -> Result<Probe<'_>, Refusal> {
    let (width, height, native, alpha) = {
        let mut reader = ImageReader::with_format(Cursor::new(&*bytes), format);
        reader.limits(limits(u32::MAX, crate::MAX_DECODED_BYTES));
        let decoder = reader.into_decoder().map_err(broken)?;
        let (width, height) = decoder.dimensions();
        let color = decoder.color_type();
        (width, height, u64::from(color.bytes_per_pixel()), color.has_alpha())
    };
    if width == 0 || height == 0 {
        return Err(Refusal::Broken("it has no pixels".into()));
    }
    // A JPEG's coefficients: three channels of 16 bits.
    let held = if format == ImageFormat::Jpeg { 6 } else { 0 };
    let peak = u64::from(width)
        .checked_mul(u64::from(height))
        .and_then(|pixels| pixels.checked_mul((native + held).max(native + 4).max(8)))
        .ok_or(Refusal::TooLarge { width, height })?;
    Ok(Probe { bytes, format, width, height, peak, alpha })
}

/// Read a DIB's header: a BMP without its 14-byte file header, as the clipboard and metafiles hold one.
///
/// # Errors
/// As [`probe`].
pub fn probe_dib(dib: Vec<u8>) -> Result<Probe<'static>, Refusal> {
    let word = |at: usize| dib.get(at..at + 4).and_then(|b| b.try_into().ok()).map(u32::from_le_bytes);
    let half = |at: usize| dib.get(at..at + 2).and_then(|b| b.try_into().ok()).map(u16::from_le_bytes);
    let none = || Refusal::Broken("its DIB header can't be read".into());
    let header = word(0).ok_or_else(none)?;
    let table = if header == 12 {
        let bits = half(10).ok_or_else(none)?;
        if bits <= 8 { 3u32 << bits } else { 0 }
    } else if header >= 40 {
        let (bits, packing, used) = (half(14).ok_or_else(none)?, word(16).ok_or_else(none)?, word(32).ok_or_else(none)?);
        let masks = if header == 40 && packing == 3 { 12 } else { 0 };
        let colors = if used > 0 { used.min(256) } else if bits <= 8 { 1 << bits } else { 0 };
        masks + colors * 4
    } else {
        return Err(none());
    };
    let start = header.checked_add(table + 14).ok_or_else(none)?;
    let size = u32::try_from(dib.len() + 14).map_err(|_| none())?;
    let mut bmp = Vec::with_capacity(dib.len() + 14);
    bmp.extend_from_slice(b"BM");
    bmp.extend_from_slice(&size.to_le_bytes());
    bmp.extend_from_slice(&[0; 4]);
    bmp.extend_from_slice(&start.to_le_bytes());
    bmp.extend_from_slice(&dib);
    read_header(Cow::Owned(bmp), ImageFormat::Bmp)
}

impl Probe<'_> {
    /// Bytes that decoding takes at its peak.
    pub fn peak_bytes(&self) -> u64 {
        self.peak
    }

    pub fn has_alpha(&self) -> bool {
        self.alpha
    }

    /// Whether decoding fits `budget` bytes.
    pub fn fits(&self, budget: u64) -> bool {
        self.peak <= budget
    }

    /// Decode within `budget` bytes.
    ///
    /// # Errors
    /// `TooLarge` when it does not fit, `Broken` for damaged data.
    pub fn decode(&self, budget: u64) -> Result<DynamicImage, Refusal> {
        let too_large = Refusal::TooLarge { width: self.width, height: self.height };
        if !self.fits(budget) {
            return Err(too_large);
        }
        let mut reader = ImageReader::with_format(Cursor::new(&*self.bytes), self.format);
        reader.limits(limits(self.width.max(self.height), budget));
        reader.decode().map_err(|e| match e {
            image::ImageError::Limits(_) => too_large,
            other => broken(other),
        })
    }
}

/// [`probe`], then [`Probe::decode`] within `budget` bytes.
///
/// # Errors
/// As those two.
pub fn decode(bytes: &[u8], budget: u64) -> Result<DynamicImage, Refusal> {
    probe(bytes)?.decode(budget)
}

/// Why a picture can't be drawn.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DrawFailure {
    /// A format we know, but it doesn't decode (damaged, cut short, too large).
    Undecodable,
    UnsupportedFormat,
}

impl DrawFailure {
    pub fn label(self) -> &'static str {
        match self {
            DrawFailure::Undecodable => "undecodable",
            DrawFailure::UnsupportedFormat => "unsupported format",
        }
    }
}

impl From<&Refusal> for DrawFailure {
    fn from(r: &Refusal) -> Self {
        match r {
            Refusal::NotAPicture | Refusal::Unsupported(_) => DrawFailure::UnsupportedFormat,
            Refusal::TooLarge { .. } | Refusal::Broken(_) => DrawFailure::Undecodable,
        }
    }
}

/// Decode a picture for drawing: no side longer than `max_side` pixels, within `budget` bytes.
///
/// # Errors
/// As [`decode`].
pub fn decode_for_drawing(bytes: &[u8], budget: u64, max_side: u32) -> Result<DynamicImage, Refusal> {
    let p = probe(bytes)?;
    if p.width > max_side || p.height > max_side {
        return Err(Refusal::Broken("a side past the limit".into()));
    }
    p.decode(budget)
}

/// Largest page-background picture that is drawn, in pixels.
pub const MAX_BACKGROUND_PIXELS: u64 = 64 * 1024 * 1024;

/// The pixel size of a page-background picture, or None when it is left out.
pub fn background_size(bytes: &[u8]) -> Option<(u32, u32)> {
    let (w, h) = dimensions(bytes)?;
    (u64::from(w) * u64::from(h) <= MAX_BACKGROUND_PIXELS).then_some((w, h))
}

/// Whether a picture decodes for drawing.
///
/// # Errors
/// Why it does not.
pub fn check_for_drawing(bytes: &[u8], max_side: u32) -> Result<(), DrawFailure> {
    decode_for_drawing(bytes, crate::MAX_DECODED_BYTES, max_side).map(|_| ()).map_err(|r| DrawFailure::from(&r))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn picture() -> DynamicImage {
        DynamicImage::from(image::RgbaImage::from_fn(5, 3, |x, y| image::Rgba([x as u8 * 50, y as u8 * 80, 9, 255])))
    }

    #[test]
    fn every_format_comes_back() {
        for format in [ImageFormat::Png, ImageFormat::Gif, ImageFormat::WebP, ImageFormat::Bmp, ImageFormat::Tiff] {
            let bytes = encode_format(&picture(), format).unwrap();
            assert_eq!(guess_format(&bytes), Some(format));
            assert_eq!(dimensions(&bytes), Some((5, 3)), "{format:?}");
            assert_eq!(decode_memory(&bytes).unwrap().to_rgba8().dimensions(), (5, 3));
        }
    }

    #[test]
    fn a_dib_is_a_bmp_without_its_header() {
        let bmp = encode_format(&DynamicImage::from(picture().to_rgb8()), ImageFormat::Bmp).unwrap();
        let probe = probe_dib(bmp[14..].to_vec()).unwrap();
        assert_eq!((probe.width, probe.height), (5, 3));
        assert_eq!(probe.decode(1 << 20).unwrap().to_rgb8(), picture().to_rgb8());
        assert!(probe_dib(vec![1, 2, 3]).is_err());
    }

    #[test]
    fn a_picture_past_the_budget_or_cut_short_is_refused() {
        let png = encode_png(&picture()).unwrap();
        assert_eq!(decode(&png, 10).unwrap_err(), Refusal::TooLarge { width: 5, height: 3 });
        assert!(matches!(decode_memory(&png[..png.len() - 30]), Err(Refusal::Broken(_))));
        assert_eq!(probe(b"<svg/>").unwrap_err(), Refusal::NotAPicture);
    }
}
