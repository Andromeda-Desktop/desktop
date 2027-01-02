//! `places OUT FILE...`: where the words of each file stand, as `pdftotext -bbox` tells it of a PDF, into OUT/NAME.html.
//! tests/places.py holds that against the PDF that Microsoft Word made of the same file.
//! `places --picture PAGE PIXELS OUT.ppm FILE`: a page as a picture.

use andromeda_word::{Word, load_fonts};
use std::fmt::Write as _;
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

fn words(word: &Word) -> String {
    let mut out = String::new();
    for page in 0..word.count() {
        let (w, h) = word.size(page).unwrap_or_default();
        let _ = writeln!(out, "<page width=\"{w:.2}\" height=\"{h:.2}\">");
        let letters = word.letters(page);
        let mut held: Option<(String, [f64; 4])> = None;
        for (c, b) in letters.text.chars().zip(&letters.boxes).chain([(' ', &[0.0; 4])]) {
            // As poppler breaks words: at a small gap, and where the letters get another size.
            let tall = b[3] - b[1];
            let apart = held.as_ref().is_some_and(|(_, h)| {
                let held = h[3] - h[1];
                // Turned letters stand above each other.
                let turned = (b[0] - h[0]).abs() < 0.1 && (b[2] - h[2]).abs() < 0.1 && b[2] - b[0] > 1.5 * tall.min(held);
                if turned || (b[0] - h[0]).abs() < 0.1 && (b[2] - h[2]).abs() < 0.1 && (b[1] > h[3] - 0.1 || b[3] < h[1] + 0.1) {
                    return b[1] - h[3] > 0.09 * (h[2] - h[0]) || h[1] - b[3] > 0.09 * (h[2] - h[0]);
                }
                b[0] - h[2] > 0.09 * held || h[0] - b[2] > 0.09 * held || (tall - held).abs() > 0.12 * held
            });
            if c.is_whitespace() || apart {
                if let Some((text, h)) = held.take() {
                    let text = text.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;");
                    let _ = writeln!(out, "<word xMin=\"{:.3}\" yMin=\"{:.3}\" xMax=\"{:.3}\" yMax=\"{:.3}\">{text}</word>", h[0], h[1], h[2], h[3]);
                }
            }
            if !c.is_whitespace() && c != '\u{fffc}' {
                let (text, h) = held.get_or_insert_with(|| (String::new(), *b));
                text.push(c);
                *h = [h[0].min(b[0]), h[1].min(b[1]), h[2].max(b[2]), h[3].max(b[3])];
            }
        }
    }
    out
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    load_fonts();
    if let [flag, page, pixels, out, file] = args.as_slice()
        && flag == "--picture"
    {
        let word = Word::open(&std::fs::read(file).unwrap(), None).unwrap();
        let (page, pixels): (usize, u32) = (page.parse().unwrap(), pixels.parse().unwrap());
        let (w, h) = word.size(page).unwrap();
        let scale = f64::from(pixels) / w;
        let tall = (h * scale).round() as u32;
        let drawn = word.draw(page, [scale, 0.0, 0.0, scale, 0.0, 0.0], pixels, tall).unwrap();
        let mut ppm = format!("P6 {pixels} {tall} 255\n").into_bytes();
        ppm.extend(drawn.as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0]]));
        std::fs::write(out, ppm).unwrap();
        return;
    }
    let (out, files) = args.split_first().expect("places OUT FILE...");
    let next = AtomicUsize::new(0);
    std::thread::scope(|scope| {
        for _ in 0..4 {
            scope.spawn(|| {
                while let Some(file) = files.get(next.fetch_add(1, Ordering::Relaxed)) {
                    let name = Path::new(file).file_stem().unwrap_or_default().to_string_lossy();
                    let from = Instant::now();
                    match Word::open(&std::fs::read(file).unwrap_or_default(), None) {
                        Ok(word) => {
                            std::fs::write(Path::new(out).join(format!("{name}.html")), words(&word)).unwrap();
                            println!("{name} {} {}", word.count(), from.elapsed().as_millis());
                        }
                        Err(e) => println!("{name} {e:?}"),
                    }
                }
            });
        }
    });
}
