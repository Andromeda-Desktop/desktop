//! Scans: photos of a printed page made here become a page that is straight, lit and says its words.

use andromeda_preview_helper::decode::Pdf;
use andromeda_preview_helper::proto::Msg;
use andromeda_preview_helper::scans::{CUT, LIT, NO_SCAN, STRAIGHTENED, TURNED, WORDS};
use rustix::fd::OwnedFd;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};

const LINE: &str = "The rent is due on the first day of each month, and both sides keep a copy of what was agreed.";

fn file(bytes: &[u8]) -> File {
    let mut file = tempfile::tempfile().unwrap();
    file.write_all(bytes).unwrap();
    file.seek(SeekFrom::Start(0)).unwrap();
    file
}

fn read(fd: Option<OwnedFd>) -> Vec<u8> {
    let mut bytes = Vec::new();
    let mut file = File::from(fd.unwrap());
    file.seek(SeekFrom::Start(0)).unwrap();
    file.read_to_end(&mut bytes).unwrap();
    bytes
}

/// A sheet full of lines on a dark table, `lean` degrees clockwise, `turned` by quarters; its pixels as RGBA.
fn photo(w: i32, h: i32, lean: f64, turned: u32, sheet: bool) -> Vec<u8> {
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, w, h).unwrap();
    {
        let cr = cairo::Context::new(&surface).unwrap();
        if sheet { cr.set_source_rgb(0.2, 0.15, 0.1) } else { cr.set_source_rgb(0.95, 0.95, 0.93) }
        cr.paint().unwrap();
        let (cw, ch) = (f64::from(w), f64::from(h));
        cr.translate(cw / 2.0, ch / 2.0);
        cr.rotate((lean + 90.0 * f64::from(turned)).to_radians());
        let (sw, sh) = if turned % 2 == 1 { (ch * 0.8, cw * 0.8) } else { (cw * 0.8, ch * 0.8) };
        cr.translate(-sw / 2.0, -sh / 2.0);
        if sheet {
            // Light from the left.
            let light = cairo::LinearGradient::new(0.0, 0.0, sw, 0.0);
            light.add_color_stop_rgb(0.0, 0.92, 0.91, 0.86);
            light.add_color_stop_rgb(1.0, 0.6, 0.59, 0.55);
            cr.set_source(&light).unwrap();
            cr.rectangle(0.0, 0.0, sw, sh);
            cr.fill().unwrap();
        }
        cr.set_source_rgb(0.1, 0.1, 0.1);
        cr.select_font_face("Liberation Serif", cairo::FontSlant::Normal, cairo::FontWeight::Normal);
        cr.set_font_size(sw / 46.0);
        for i in 0..24_u8 {
            cr.move_to(sw * 0.08, sh * (0.1 + f64::from(i) * 0.034));
            // Lines that say the same would stand in columns.
            let words: Vec<&str> = LINE.split(' ').collect();
            let said: Vec<&str> = (0..14).map(|k| words[(usize::from(i) * 7 + k * usize::from(1 + i % 3)) % words.len()]).collect();
            cr.show_text(&said.join(" ")).unwrap();
        }
    }
    surface.flush();
    let data = surface.data().unwrap();
    data.as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0], 255]).collect()
}

fn document(photos: &[(i32, i32, Vec<u8>)]) -> Vec<u8> {
    let mut pdf = Pdf::open(file(&andromeda_pdf::scanned::empty())).unwrap();
    for (i, (w, h, pixels)) in photos.iter().enumerate() {
        let more = if i + 1 < photos.len() { 2 } else { 0 };
        pdf.pages_in(i as u32, (*w as u32, *h as u32), 1 | more, Some(file(pixels).into())).unwrap();
    }
    let out = tempfile::NamedTempFile::new().unwrap();
    pdf.save(true, Some(out.reopen().unwrap().into())).unwrap();
    std::fs::read(out.path()).unwrap()
}

fn number(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at * 4..at * 4 + 4].try_into().unwrap())
}

/// The way of the lines of a page, drawn: how sharply full and empty rows follow each other.
fn rows(pdf: &mut Pdf, page: u32) -> (u32, u32, f64) {
    let (msg, fd) = pdf.render(page, 600, 4000).unwrap();
    let Msg { b: w, c: h, d: stride, .. } = msg;
    let data = read(Some(fd));
    let row = |y: u32| (0..w).map(|x| f64::from(data[(y * stride + x * 4) as usize])).sum::<f64>() / f64::from(w);
    let all: Vec<f64> = (0..h).map(row).collect();
    (w, h, all.windows(2).map(|p| (p[1] - p[0]).abs()).sum::<f64>() / f64::from(h))
}

#[test]
fn a_photo_of_a_sheet_becomes_a_page_with_words() {
    let bytes = document(&[(1200, 1600, photo(1200, 1600, 4.0, 0, true))]);
    let mut worker = Pdf::open(file(&bytes)).unwrap();
    let (msg, fd) = worker.scan_make(0).unwrap();
    assert_eq!(msg.b & (CUT | LIT | TURNED | NO_SCAN), CUT | LIT, "{msg:?}");
    let (w, h) = (msg.c, msg.d);
    // The sheet was 960 x 1280.
    assert!((f64::from(w) / f64::from(h) - 0.75).abs() < 0.03, "{w} x {h}");
    let made = read(fd);
    let (pixels, fd) = worker.scan_pixels().unwrap();
    assert_eq!((pixels.a, pixels.b, pixels.d), (w, h, 1));
    assert_eq!(read(Some(fd)).len(), (w * h) as usize);
    assert!(worker.scan_pixels().is_err(), "the pixels are told once");

    // Two words, one of them in Devanagari.
    let mut body = made.clone();
    body.extend_from_slice(&2_u32.to_le_bytes());
    let (fw, fh) = (w as f32, h as f32);
    for (text, x0, x1) in [("Rent", 0.1, 0.2), ("भाडा", 0.25, 0.35)] {
        for (x, y) in [(x0, 0.1), (x1, 0.1), (x1, 0.12), (x0, 0.12)] {
            body.extend_from_slice(&(x * fw).to_le_bytes());
            body.extend_from_slice(&(y * fh).to_le_bytes());
        }
        body.extend_from_slice(&(text.len() as u32).to_le_bytes());
        body.extend_from_slice(text.as_bytes());
    }
    let mut pdf = Pdf::open(file(&bytes)).unwrap();
    let before = rows(&mut pdf, 0);
    pdf.scan_keep(0, Some(file(&body).into())).unwrap();
    let (msg, _) = pdf.scan_go(false).unwrap();
    assert_eq!((msg.a, msg.b, msg.c), (1, 1, 1), "one page changed, in one step");
    let after = rows(&mut pdf, 0);
    assert!(after.2 > before.2 * 3.0, "{before:?} {after:?}");

    let out = tempfile::NamedTempFile::new().unwrap();
    pdf.save(false, Some(out.reopen().unwrap().into())).unwrap();
    let doc = poppler::Document::from_file(&format!("file://{}", out.path().display()), None).unwrap();
    let page = doc.page(0).unwrap();
    let text = page.text().unwrap();
    assert_eq!(text.split_whitespace().collect::<Vec<_>>(), ["Rent", "भाडा"]);
    let found = page.find_text("Rent");
    let (pw, ph) = page.size();
    assert!((found[0].x1() / pw - 0.1).abs() < 0.01 && (found[0].x2() / pw - 0.2).abs() < 0.01, "{} {}", found[0].x1() / pw, found[0].x2() / pw);
    assert!((1.0 - found[0].y2() / ph - 0.1).abs() < 0.012, "{}", 1.0 - found[0].y2() / ph);

    pdf.step(true).unwrap();
    assert_eq!(rows(&mut pdf, 0), before, "undone");
    // Nothing waits any more.
    assert_eq!(pdf.scan_go(false).unwrap().0.a, 0);
    let _ = number(&made, 0);
}

#[test]
fn a_page_on_its_side_stands_up_and_a_crooked_one_is_straightened() {
    let bytes = document(&[(1600, 1200, photo(1600, 1200, 1.5, 3, false)), (1200, 1600, photo(1200, 1600, -2.0, 2, false))]);
    let mut worker = Pdf::open(file(&bytes)).unwrap();
    assert_eq!(worker.scan_any().unwrap().a, 2);
    let mut pdf = Pdf::open(file(&bytes)).unwrap();
    for page in 0..2 {
        let (msg, fd) = worker.scan_make(page).unwrap();
        assert_eq!(msg.b & (STRAIGHTENED | TURNED | CUT), STRAIGHTENED | TURNED, "{msg:?}");
        assert!(msg.c < msg.d, "upright");
        let mut body = read(fd);
        body.extend_from_slice(&0_u32.to_le_bytes());
        pdf.scan_keep(page, Some(file(&body).into())).unwrap();
    }
    let before = rows(&mut pdf, 1).2;
    assert_eq!(pdf.scan_go(false).unwrap().0.a, 2);
    let (w, h, sharp) = rows(&mut pdf, 0);
    assert!(w < h && sharp > before * 2.0, "{sharp} {before}");
    assert!(rows(&mut pdf, 1).2 > before * 2.0);
}

#[test]
fn a_page_of_text_is_no_scan() {
    let mut out = Vec::new();
    {
        let surface = cairo::PdfSurface::for_stream(400.0, 500.0, Vec::new()).unwrap();
        let cr = cairo::Context::new(&surface).unwrap();
        cr.move_to(40.0, 60.0);
        cr.show_text(LINE).unwrap();
        cr.show_page().unwrap();
        drop(cr);
        out.extend(surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap().iter());
    }
    let mut pdf = Pdf::open(file(&out)).unwrap();
    let (msg, fd) = pdf.scan_make(0).unwrap();
    assert_eq!(msg.b, NO_SCAN);
    assert!(fd.is_none());
    assert!(pdf.scan_make(1).is_err());
    assert!(pdf.scan_keep(0, Some(file(&[1, 2, 3]).into())).is_err());
}

#[test]
fn words_from_an_earlier_reading_stay_on_what_they_name() {
    let bytes = document(&[(1200, 1600, photo(1200, 1600, 4.0, 0, true))]);
    let mut pdf = Pdf::open(file(&bytes)).unwrap();
    let page = poppler::Document::from_bytes(&glib::Bytes::from(&bytes), None).unwrap().page(0).unwrap().size();
    // Over the photo as it is: "Rent paid" from a tenth of the sheet, which leans by four degrees.
    let mut body: Vec<u8> = [page.0 as f32, page.1 as f32, 0.0, 0.0, 0.0, 0.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    for v in [1200_u32, 1600, 0, 0, 2] {
        body.extend_from_slice(&v.to_le_bytes());
    }
    let (sin, cos) = 4.0_f64.to_radians().sin_cos();
    for (text, x0, x1) in [("Rent", 0.1, 0.2), ("भाडा", 0.25, 0.35)] {
        for (u, v) in [(x0, 0.1), (x1, 0.1), (x1, 0.12), (x0, 0.12)] {
            let (x, y): (f64, f64) = ((u - 0.5) * 960.0, (v - 0.5) * 1280.0);
            body.extend_from_slice(&((x * cos - y * sin + 600.0) as f32).to_le_bytes());
            body.extend_from_slice(&((x * sin + y * cos + 800.0) as f32).to_le_bytes());
        }
        body.extend_from_slice(&(text.len() as u32).to_le_bytes());
        body.extend_from_slice(text.as_bytes());
    }
    pdf.scan_keep(0, Some(file(&body).into())).unwrap();
    assert_eq!(pdf.scan_go(false).unwrap().0.a, 1);
    let out = tempfile::NamedTempFile::new().unwrap();
    pdf.save(false, Some(out.reopen().unwrap().into())).unwrap();

    let mut pdf = Pdf::open(out.reopen().unwrap()).unwrap();
    let (msg, fd) = pdf.scan_make(0).unwrap();
    assert_eq!(msg.b & (CUT | WORDS), CUT | WORDS, "{msg:?}");
    pdf.scan_keep(0, fd).unwrap();
    assert_eq!(pdf.scan_go(false).unwrap().0.a, 1);
    pdf.save(false, Some(out.reopen().unwrap().into())).unwrap();
    let page = poppler::Document::from_file(&format!("file://{}", out.path().display()), None).unwrap().page(0).unwrap();
    assert_eq!(page.text().unwrap().split_whitespace().collect::<Vec<_>>(), ["Rent", "भाडा"]);
    let (pw, ph) = page.size();
    for (text, x0, x1) in [("Rent", 0.1, 0.2), ("भाडा", 0.25, 0.35)] {
        let found = page.find_text(text);
        assert!((found[0].x1() / pw - x0).abs() < 0.01 && (found[0].x2() / pw - x1).abs() < 0.01, "{text} {} {}", found[0].x1() / pw, found[0].x2() / pw);
        assert!((1.0 - found[0].y2() / ph - 0.1).abs() < 0.012, "{}", 1.0 - found[0].y2() / ph);
    }
    // Clean, and read: nothing is left to do.
    let mut pdf = Pdf::open(out.reopen().unwrap()).unwrap();
    assert_eq!(pdf.scan_make(0).unwrap().0.b, WORDS);
}
