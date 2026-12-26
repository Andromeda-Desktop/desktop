//! letters PAGE.ppm OUT ...: the letters on each picture of an upright page, 400 bytes each, for tools/upright.py.
use andromeda_pdf::scan::{Photo, letters_on};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    for pair in args.chunks_exact(2) {
        let data = std::fs::read(&pair[0])?;
        // P6, width, height, 255, and one byte before the pixels.
        let mut parts = data.splitn(4, |b| b.is_ascii_whitespace());
        let number = |b: Option<&[u8]>| std::str::from_utf8(b.unwrap_or_default()).unwrap_or_default().parse::<usize>();
        let (kind, width, height, rest) = (parts.next(), number(parts.next())?, number(parts.next())?, parts.next().unwrap_or_default());
        if kind != Some(b"P6") || !rest.starts_with(b"255") || rest.len() != 4 + width * height * 3 {
            return Err(format!("{} is no picture this reads", pair[0]).into());
        }
        let letters = letters_on(&Photo { width, height, rgb: &rest[4..] });
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let bytes: Vec<u8> = letters.iter().flatten().map(|v| (v * 255.0).round() as u8).collect();
        std::fs::write(&pair[1], bytes)?;
    }
    Ok(())
}
