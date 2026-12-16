//! QR decoding from image files and camera frames.

use crate::Fail;
use crate::wifi::Payload;
use image::imageops::{self, FilterType};
use image::{GrayImage, ImageFormat, ImageReader};
use std::io::Cursor;

pub const MAX_INPUT_BYTES: usize = 32 << 20;
const MAX_PIXELS: u64 = 40_000_000;
const DOWNSCALE_ABOVE: u32 = 800;

pub fn decode_image(bytes: &[u8]) -> Result<Option<Payload>, Fail> {
    let reader = || ImageReader::new(Cursor::new(bytes)).with_guessed_format().map_err(|_| Fail::error("read-failed"));
    let format = reader()?.format();
    if !matches!(format, Some(ImageFormat::Png | ImageFormat::Jpeg | ImageFormat::WebP)) {
        return Err(Fail::error("unsupported-image"));
    }
    let (width, height) = reader()?.into_dimensions().map_err(|_| Fail::error("invalid-image"))?;
    if u64::from(width) * u64::from(height) > MAX_PIXELS {
        return Err(Fail::error("too-large"));
    }
    let gray = reader()?.decode().map_err(|_| Fail::error("invalid-image"))?.into_luma8();
    Ok(find(&gray))
}

pub fn find(gray: &GrayImage) -> Option<Payload> {
    if let Some(text) = scan(gray) {
        return Some(Payload::from_text(&text));
    }
    let (width, height) = gray.dimensions();
    if width.max(height) > DOWNSCALE_ABOVE {
        let half = imageops::resize(gray, (width / 2).max(1), (height / 2).max(1), FilterType::Triangle);
        return scan(&half).map(|text| Payload::from_text(&text));
    }
    None
}

fn scan(gray: &GrayImage) -> Option<String> {
    let width = gray.width() as usize;
    let raw = gray.as_raw();
    let mut prepared =
        rqrr::PreparedImage::prepare_from_greyscale(width, gray.height() as usize, |x, y| raw[y * width + x]);
    for grid in prepared.detect_grids() {
        let mut out = Vec::new();
        if grid.decode_to(&mut out).is_ok() {
            return Some(String::from_utf8_lossy(&out).into_owned());
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::{DynamicImage, ImageEncoder, Luma};
    use qrcode::{Color, EcLevel, QrCode};

    fn render(text: &str, module: u32) -> GrayImage {
        let code = QrCode::with_error_correction_level(text, EcLevel::M).unwrap();
        let n = u32::try_from(code.width()).unwrap();
        let quiet = 4;
        let side = (n + 2 * quiet) * module;
        let colors = code.to_colors();
        GrayImage::from_fn(side, side, |x, y| {
            let (mx, my) = (x / module, y / module);
            let dark = mx >= quiet
                && my >= quiet
                && mx < quiet + n
                && my < quiet + n
                && colors[((my - quiet) * n + (mx - quiet)) as usize] == Color::Dark;
            Luma([if dark { 0 } else { 255 }])
        })
    }

    fn png(img: &GrayImage) -> Vec<u8> {
        let mut out = Vec::new();
        image::codecs::png::PngEncoder::new(&mut out)
            .write_image(img.as_raw(), img.width(), img.height(), image::ExtendedColorType::L8)
            .unwrap();
        out
    }

    fn jpeg(img: &GrayImage) -> Vec<u8> {
        let mut out = Vec::new();
        image::codecs::jpeg::JpegEncoder::new_with_quality(&mut out, 85)
            .write_image(img.as_raw(), img.width(), img.height(), image::ExtendedColorType::L8)
            .unwrap();
        out
    }

    fn text(payload: Option<Payload>) -> String {
        match payload {
            Some(Payload::Text { text }) => text,
            other => panic!("expected text, got {other:?}"),
        }
    }

    #[test]
    fn png_text() {
        let found = decode_image(&png(&render("https://example.org/a?b=c", 6))).unwrap();
        assert_eq!(text(found), "https://example.org/a?b=c");
    }

    #[test]
    fn jpeg_text() {
        let found = decode_image(&jpeg(&render("hello from a jpeg", 6))).unwrap();
        assert_eq!(text(found), "hello from a jpeg");
    }

    #[test]
    fn wifi_payload() {
        let found = decode_image(&png(&render("WIFI:T:WPA;S:campus;P:hunter22;H:true;;", 6))).unwrap();
        assert_eq!(
            found,
            Some(Payload::Wifi {
                ssid: "campus".into(),
                security: crate::wifi::Security::Wpa,
                password: Some("hunter22".into()),
                hidden: true,
                eap: None,
            })
        );
    }

    #[test]
    fn rotated_and_embedded_in_a_photo() {
        let code = render("rotated payload", 5);
        let turned = DynamicImage::ImageLuma8(code).rotate90().to_luma8();
        let mut canvas = GrayImage::from_pixel(turned.width() + 200, turned.height() + 160, Luma([200]));
        imageops::overlay(&mut canvas, &turned, 120, 90);
        assert_eq!(text(decode_image(&png(&canvas)).unwrap()), "rotated payload");
    }

    #[test]
    fn large_image_is_found_after_downscaling() {
        let code = render("big picture", 40);
        assert!(code.width() > DOWNSCALE_ABOVE);
        assert_eq!(text(decode_image(&png(&code)).unwrap()), "big picture");
    }

    #[test]
    fn no_code_is_none() {
        let blank = GrayImage::from_pixel(300, 300, Luma([180]));
        assert_eq!(decode_image(&png(&blank)).unwrap(), None);
    }

    #[test]
    fn garbage_is_an_error() {
        assert_eq!(decode_image(b"not an image").unwrap_err(), Fail::error("unsupported-image"));
    }

    #[test]
    fn truncated_png_is_an_error() {
        let bytes = png(&render("x", 6));
        assert_eq!(decode_image(&bytes[..bytes.len() / 2]).unwrap_err(), Fail::error("invalid-image"));
    }

    #[test]
    fn too_many_pixels_is_too_large() {
        let mut bytes = Vec::new();
        image::codecs::png::PngEncoder::new_with_quality(
            &mut bytes,
            image::codecs::png::CompressionType::Fast,
            image::codecs::png::FilterType::NoFilter,
        )
        .write_image(&vec![255u8; 7000 * 7000], 7000, 7000, image::ExtendedColorType::L8)
        .unwrap();
        assert_eq!(decode_image(&bytes).unwrap_err(), Fail::error("too-large"));
    }
}
