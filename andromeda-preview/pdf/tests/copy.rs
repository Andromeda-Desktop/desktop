//! "Save a copy": smaller, without its details, and with a page left as it was.

use andromeda_pdf::copy::{Shrink, clean, details, largest, shrink};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::qpdf::{Decode, Protect, Write};

/// A page with a photo of 1200 x 900 pixels, shown at 300 x 225 points, and one who made it.
fn with_photo() -> Vec<u8> {
    let (w, h) = (1200, 900);
    let mut rgb = Vec::with_capacity(w * h * 3);
    for y in 0..h {
        for x in 0..w {
            let wave = |by: f64| ((((x * 7 + y * 3) as f64) / by).sin() * 90.0 + 128.0) as u8;
            rgb.extend([wave(91.0), wave(47.0).wrapping_add((x * y % 23) as u8), wave(133.0)]);
        }
    }
    let surface = cairo::PdfSurface::for_stream(400.0, 300.0, Vec::<u8>::new()).unwrap();
    drop(cairo::Context::new(&surface).unwrap());
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let mut doc = Doc::open(bytes, b"").unwrap();
    let photo = Dict::new()
        .with("Subtype", "Image")
        .with("Width", w as i64)
        .with("Height", h as i64)
        .with("BitsPerComponent", 8)
        .with("ColorSpace", "DeviceRGB");
    let photo = doc.add_stream(photo, rgb);
    let draw = doc.add_stream(Dict::new(), b"q 300 0 0 225 50 40 cm /Im Do Q".to_vec());
    let page = doc.pages()[0].id;
    doc.change(page, |d| {
        d.set("Contents", draw);
        d.set("Resources", Dict::new().with("XObject", Dict::new().with("Im", photo)));
    });
    if let Some(info) = doc.trailer().get("Info").and_then(Obj::id) {
        doc.change(info, |d| d.set("Author", Obj::text("Someone")));
    }
    let note = Dict::new()
        .with("Type", "Annot")
        .with("Subtype", "Text")
        .with("Rect", numbers(&[10.0, 10.0, 30.0, 30.0]))
        .with("Contents", Obj::text("Keep me"))
        .with("T", Obj::text("Someone"));
    let note = doc.add(note);
    doc.change(page, |d| d.set("Annots", vec![Obj::Ref(note)]));
    doc.commit(vec![0]);
    doc.save(&Write::default()).unwrap()
}

fn made(bytes: &[u8], sharp: u8) -> Vec<u8> {
    let mut doc = Doc::open(bytes.to_vec(), b"").unwrap();
    assert_eq!(shrink(&mut doc, Shrink::at(sharp)), 1);
    doc.save(&Write { pack: true, protect: Protect::Keep }).unwrap()
}

/// How far two pictures of the first page are apart, 0 to 255.
fn apart(a: &[u8], b: &[u8]) -> f64 {
    let draw = |bytes: &[u8]| {
        let doc = poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap();
        let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, 400, 300).unwrap();
        doc.page(0).unwrap().render(&cairo::Context::new(&surface).unwrap());
        let data = surface.data().unwrap().to_vec();
        data
    };
    let (a, b) = (draw(a), draw(b));
    a.iter().zip(&b).map(|(x, y)| f64::from(x.abs_diff(*y))).sum::<f64>() / a.len() as f64
}

#[test]
fn photos_get_smaller_and_look_the_same() {
    let now = with_photo();
    let small = made(&now, 0);
    let sharp = made(&now, 100);
    assert!(small.len() < sharp.len() && sharp.len() < now.len(), "{} {} {}", small.len(), sharp.len(), now.len());
    assert!(apart(&now, &small) < 8.0, "{}", apart(&now, &small));
    assert!(apart(&now, &sharp) < 3.0, "{}", apart(&now, &sharp));
}

/// As plain letters, which some programs write every stream in.
fn as_letters(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for (line, four) in data.chunks(4).enumerate() {
        let mut bytes = [0; 4];
        bytes[..four.len()].copy_from_slice(four);
        let mut value = u32::from_be_bytes(bytes);
        let mut five = [0; 5];
        for digit in five.iter_mut().rev() {
            *digit = b'!' + (value % 85) as u8;
            value /= 85;
        }
        if four.len() == 4 && five == *b"!!!!!" { out.push(b'z') } else { out.extend(&five[..=four.len()]) }
        if line % 15 == 14 {
            out.push(b'\n');
        }
    }
    out.extend(b"~>");
    out
}

#[test]
fn a_photo_written_in_letters_is_one_too() {
    let doc = Doc::open(made(&with_photo(), 100), b"").unwrap();
    let is_photo = |doc: &Doc, id| doc.get(id).dict().is_some_and(|d| d.is("Subtype", "Image"));
    let id = doc.ids().find(|id| is_photo(&doc, *id)).unwrap();
    let mut jpeg = doc.data(id, Decode::None).unwrap();
    // Where it was taken, as a camera writes it.
    jpeg.splice(2..2, b"\xff\xe1\x00\x10Exif\0\0here it is".iter().copied().take(18));
    for (filters, data) in [
        (vec!["ASCII85Decode", "DCTDecode"], as_letters(&jpeg)),
        (vec!["ASCIIHexDecode", "DCTDecode"], jpeg.iter().flat_map(|b| format!("{b:02x}").into_bytes()).chain(*b">").collect()),
    ] {
        let mut now = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
        let id = now.ids().find(|id| is_photo(&now, *id)).unwrap();
        let Obj::Stream(mut stream) = now.get(id) else { panic!() };
        stream.dict.set("Filter", filters.into_iter().map(Obj::from).collect::<Vec<_>>());
        stream.data = Some(std::sync::Arc::new(data));
        now.set(id, stream);
        now.commit(vec![0]);
        let written = now.save(&Write::default()).unwrap();
        let small = made(&written, 0);
        assert!(small.len() * 3 < written.len(), "{} {}", small.len(), written.len());
        assert!(apart(&written, &small) < 8.0);
        let mut told = Doc::open(written, b"").unwrap();
        assert_eq!(details(&told).photos, 1);
        clean(&mut told);
        let clean = told.save(&Write::default()).unwrap();
        assert!(!clean.windows(4).any(|w| w == b"Exif"));
        assert_eq!(details(&Doc::open(clean, b"").unwrap()).photos, 0);
    }
}

#[test]
fn the_photo_to_compare_is_found() {
    let place = largest(&Doc::open(with_photo(), b"").unwrap()).unwrap();
    assert_eq!((place.page, place.area), (0, [50.0, 40.0, 350.0, 265.0]));
}

#[test]
fn details_leave_and_the_words_stay() {
    let mut doc = Doc::open(with_photo(), b"").unwrap();
    assert_eq!(details(&doc).author.as_deref(), Some("Someone"));
    clean(&mut doc);
    let bytes = doc.save(&Write::default()).unwrap();
    let doc = Doc::open(bytes.clone(), b"").unwrap();
    assert_eq!(details(&doc).author, None);
    assert!(!bytes.windows(7).any(|w| w == b"Someone"));
    assert!(bytes.windows(7).any(|w| w == b"Keep me"));
}

#[test]
fn a_page_tree_named_as_the_details_stays() {
    // Object 2 is the page tree here, as some files have it.
    let mut file = b"%PDF-1.4\n".to_vec();
    let mut at = Vec::new();
    for (n, body) in ["<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>"].iter().enumerate()
    {
        at.push(file.len());
        file.extend(format!("{} 0 obj\n{body}\nendobj\n", n + 1).bytes());
    }
    let xref = file.len();
    file.extend(b"xref\n0 4\n0000000000 65535 f \n");
    for at in at {
        file.extend(format!("{at:010} 00000 n \n").bytes());
    }
    file.extend(format!("trailer\n<< /Size 4 /Root 1 0 R /Info 2 0 R >>\nstartxref\n{xref}\n%%EOF\n").bytes());
    let mut doc = Doc::open(file, b"").unwrap();
    clean(&mut doc);
    let doc = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
    assert_eq!(doc.pages().len(), 1);
}
