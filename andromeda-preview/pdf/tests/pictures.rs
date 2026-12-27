//! The pictures of a document as files.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::pictures::{pictures, sheets};
use andromeda_pdf::qpdf::Write;

/// A page of 600 x 800 points with these pictures: how each lies, what it is and its bytes.
fn page(turn: i64, all: Vec<([f64; 6], Dict, Vec<u8>)>) -> Doc {
    let surface = cairo::PdfSurface::for_stream(600.0, 800.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.show_page().unwrap();
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let mut doc = Doc::open(bytes, b"").unwrap();
    let (mut names, mut text) = (Dict::new(), String::new());
    for (i, (m, dict, data)) in all.into_iter().enumerate() {
        let id = doc.add_stream(dict.with("Type", "XObject").with("Subtype", "Image"), data);
        names.set(&format!("P{i}"), Obj::Ref(id));
        text += &format!("q {} {} {} {} {} {} cm /P{i} Do Q\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    let contents = doc.add_stream(Dict::new(), text.into_bytes());
    let id = doc.pages()[0].id;
    doc.change(id, |d| {
        d.set("Contents", Obj::Ref(contents));
        d.set("MediaBox", numbers(&[0.0, 0.0, 600.0, 800.0]));
        d.set("Rotate", turn);
        d.set("Resources", Dict::new().with("XObject", names));
    });
    doc.commit(vec![0]);
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

fn plain(w: i64, h: i64) -> Dict {
    Dict::new().with("Width", w).with("Height", h).with("BitsPerComponent", 8).with("ColorSpace", "DeviceRGB")
}

/// Every pixel its own: red says how far right, green how far down.
fn marked(w: u8, h: u8, from: u8) -> Vec<u8> {
    (0..h).flat_map(|y| (0..w).flat_map(move |x| [x, from + y, 200])).collect()
}

/// The pixels of the n-th sheet: width, height, and red, green, blue, cover of each.
fn drawn(doc: Doc, n: usize) -> (i32, i32, Vec<[u8; 4]>) {
    let all = pictures(&doc, 0..1);
    let sheets = sheets(doc, &all).unwrap();
    let sheets = poppler::Document::from_bytes(&glib::Bytes::from(&sheets), None).unwrap();
    let page = sheets.page(i32::try_from(n).unwrap()).unwrap();
    #[allow(clippy::cast_possible_truncation)]
    let (w, h) = (page.size().0 as i32, page.size().1 as i32);
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, w, h).unwrap();
    page.render(&cairo::Context::new(&surface).unwrap());
    surface.flush();
    let data = surface.data().unwrap();
    (w, h, data.as_chunks::<4>().0.iter().map(|p| [p[2], p[1], p[0], p[3]]).collect())
}

#[test]
fn a_picture_comes_out_pixel_for_pixel() {
    let doc = page(0, vec![([100.0, 0.0, 0.0, 80.0, 50.0, 50.0], plain(50, 40), marked(50, 40, 0))]);
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (50, 40));
    let want: Vec<[u8; 4]> = marked(50, 40, 0).as_chunks::<3>().0.iter().map(|p| [p[0], p[1], p[2], 255]).collect();
    assert_eq!(pixels, want);
}

#[test]
fn it_stands_as_the_reader_sees_it() {
    // On its side in the file, and the page turned once more: upside down.
    let doc = page(90, vec![([0.0, -100.0, 80.0, 0.0, 50.0, 200.0], plain(50, 40), marked(50, 40, 0))]);
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (50, 40));
    assert_eq!(pixels[0], [49, 39, 200, 255]);
    // A quarter to the right: what was at the bottom left is at the top left.
    let doc = page(0, vec![([0.0, -100.0, 80.0, 0.0, 50.0, 200.0], plain(50, 40), marked(50, 40, 0))]);
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (40, 50));
    assert_eq!((pixels[0], pixels[39]), ([0, 39, 200, 255], [0, 0, 200, 255]));
}

#[test]
fn strips_are_one_picture_again() {
    let strip = |i: u8| ([120.0, 0.0, 0.0, 20.0, 50.0, 300.0 - 20.0 * f64::from(i)], plain(120, 20), marked(120, 20, 20 * i));
    let doc = page(0, vec![strip(2), strip(0), strip(1)]);
    assert_eq!(pictures(&doc, 0..1).len(), 1);
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (120, 60));
    let want: Vec<[u8; 4]> = marked(120, 60, 0).as_chunks::<3>().0.iter().map(|p| [p[0], p[1], p[2], 255]).collect();
    assert!(pixels == want);
}

#[test]
fn photos_side_by_side_stay_apart_and_each_comes_once() {
    let at = |x: f64, y: f64| [100.0, 0.0, 0.0, 80.0, x, y];
    let photo = |from: u8| (plain(50, 40), marked(50, 40, from));
    let ((a, a1), (b, b1), (c, c1)) = (photo(0), photo(9), photo(0));
    // The last is the first one again; the line is too thin for a picture.
    let line = (plain(50, 4), marked(50, 4, 0));
    let doc = page(0, vec![(at(100.0, 100.0), a, a1), (at(200.0, 100.0), b, b1), (at(100.0, 400.0), c, c1), (at(300.0, 600.0), line.0, line.1)]);
    assert_eq!(pictures(&doc, 0..1).len(), 2);
}

/// A JPEG of 64 x 48, dark at its left.
fn photo() -> Vec<u8> {
    let rgb = (0..48).flat_map(|_| (0..64_u8).flat_map(|x| [x * 3, x * 2, 90])).collect();
    andromeda_pdf::copy::jpeg(64, 48, rgb, 90).unwrap()
}

#[test]
fn a_photo_comes_out_as_it_is_and_says_which_way_up() {
    let dict = || plain(64, 48).with("Filter", "DCTDecode");
    let doc = page(0, vec![([100.0, 0.0, 0.0, 75.0, 50.0, 50.0], dict(), photo())]);
    let all = pictures(&doc, 0..1);
    assert!(all[0].photo && all[0].whole);
    assert_eq!(all[0].jpeg(&doc).unwrap(), photo());
    // On a page that is turned it says so, and its picture is the same bytes.
    let doc = page(90, vec![([100.0, 0.0, 0.0, 75.0, 50.0, 50.0], dict(), photo())]);
    let made = pictures(&doc, 0..1)[0].jpeg(&doc).unwrap();
    let at = made.windows(4).position(|w| w == b"Exif").unwrap();
    assert_eq!(made[at + 6..at + 26], *b"MM\0\x2a\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0\x06");
    let photo = photo();
    assert!(made.ends_with(&photo[photo.len() - 200..]));
    // One that says a way of its own, which a document pays no heed to: that is put right.
    let mut wrong = made[..2].to_vec();
    wrong.extend_from_slice(&made[2..]);
    let doc = page(0, vec![([100.0, 0.0, 0.0, 75.0, 50.0, 50.0], dict(), wrong)]);
    let made = pictures(&doc, 0..1)[0].jpeg(&doc).unwrap();
    assert_eq!((made[at + 25], made.windows(4).filter(|w| w == b"Exif").count()), (1, 1));
}

#[test]
fn a_photo_that_fades_keeps_how() {
    let mut doc = page(0, vec![([100.0, 0.0, 0.0, 75.0, 50.0, 50.0], plain(64, 48).with("Filter", "DCTDecode"), photo())]);
    let id = doc.ids().find(|id| doc.get(*id).dict().is_some_and(|d| d.is("Subtype", "Image"))).unwrap();
    let mask = |v: fn(usize) -> u8| (0..64 * 48).map(|i| v(i % 64)).collect::<Vec<u8>>();
    let gray = plain(64, 48).with("ColorSpace", "DeviceGray").with("Type", "XObject").with("Subtype", "Image");
    let cover = doc.add_stream(gray, mask(|x| if x < 32 { 0 } else { 255 }));
    doc.change(id, |d| d.set("SMask", Obj::Ref(cover)));
    doc.commit(vec![0]);
    assert!(!pictures(&doc, 0..1)[0].photo);
    // Nothing of it hidden: it is a plain photo.
    let gray = plain(64, 48).with("ColorSpace", "DeviceGray").with("Type", "XObject").with("Subtype", "Image");
    let full = doc.add_stream(gray, mask(|_| 255));
    doc.change(id, |d| d.set("SMask", Obj::Ref(full)));
    doc.commit(vec![0]);
    assert!(pictures(&doc, 0..1)[0].whole);
    doc.change(id, |d| d.set("SMask", Obj::Ref(cover)));
    doc.commit(vec![0]);
    let (_, _, pixels) = drawn(doc, 0);
    assert_eq!((pixels[5][3], pixels[60][3]), (0, 255));
}

#[test]
fn a_scanned_page_keeps_its_letters_on_its_paper() {
    let paper = ([600.0, 0.0, 0.0, 800.0, 0.0, 0.0], plain(64, 48).with("Filter", "DCTDecode"), photo());
    let letters = Dict::new().with("Width", 1200).with("Height", 400).with("BitsPerComponent", 1).with("ImageMask", Obj::Bool(true));
    let doc = page(90, vec![paper, ([600.0, 0.0, 0.0, 200.0, 0.0, 300.0], letters, [vec![0; 150 * 399], vec![255; 150]].concat())]);
    let all = pictures(&doc, 0..1);
    assert_eq!((all.len(), all[0].photo, all[0].whole), (1, true, false));
    // As fine as its letters, and turned as the page is.
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (1600, 1200));
    assert_eq!(pixels[600 * 1600 + 800], [0, 0, 0, 255]);
    assert!(pixels[600 * 1600 + 100][2] > 60);
}

#[test]
fn what_lies_under_another_picture_is_left_out() {
    let at = |x: f64| [100.0, 0.0, 0.0, 80.0, x, 50.0];
    let doc = page(0, vec![(at(50.0), plain(50, 40), marked(50, 40, 0)), (at(55.0), plain(50, 40), marked(50, 40, 9)), (at(120.0), plain(50, 40), marked(50, 40, 20))]);
    assert_eq!(pictures(&doc, 0..1).iter().map(|p| p.area[0]).collect::<Vec<_>>(), [55.0, 120.0]);
}

#[test]
fn shadows_and_plain_boxes_are_no_pictures() {
    let mut doc = page(0, vec![
        ([100.0, 0.0, 0.0, 80.0, 50.0, 50.0], plain(50, 40), vec![7; 50 * 40 * 3]),
        ([100.0, 0.0, 0.0, 80.0, 50.0, 250.0], plain(50, 40), vec![0; 50 * 40 * 3]),
        ([100.0, 0.0, 0.0, 80.0, 50.0, 450.0], plain(50, 40), vec![9; 50 * 40 * 3]),
    ]);
    let ids: Vec<_> = doc.ids().filter(|id| doc.get(*id).dict().is_some_and(|d| d.is("Subtype", "Image"))).collect();
    // One fades as a shadow does; one is a sign with sharp edges.
    for (id, sharp) in [(ids[1], false), (ids[2], true)] {
        let mask = (0..50 * 40_u32).map(|i| if sharp { if i % 50 < 20 { 0 } else { 255 } } else { (i % 50) as u8 }).collect();
        let cover = doc.add_stream(plain(50, 40).with("ColorSpace", "DeviceGray").with("Type", "XObject").with("Subtype", "Image"), mask);
        doc.change(id, |d| d.set("SMask", Obj::Ref(cover)));
    }
    doc.commit(vec![0]);
    let all = pictures(&doc, 0..1);
    assert_eq!(all.iter().map(|p| p.area[1]).collect::<Vec<_>>(), [450.0]);
}

#[test]
fn a_fax_is_not_squeezed_and_signs_are_left_out() {
    let ink = |w: i64, h: i64| Dict::new().with("Width", w).with("Height", h).with("BitsPerComponent", 1).with("ImageMask", Obj::Bool(true));
    // Twice as fine across as down, as faxes are.
    let fax = ([200.0, 0.0, 0.0, 200.0, 50.0, 300.0], ink(400, 200), vec![0b1111_0000; 50 * 200]);
    let sign = ([10.0, 0.0, 0.0, 10.0, 400.0, 300.0], ink(64, 64), vec![0; 8 * 64]);
    let doc = page(0, vec![fax, sign]);
    assert_eq!(pictures(&doc, 0..1).len(), 1);
    let (w, h, pixels) = drawn(doc, 0);
    assert_eq!((w, h), (400, 400));
    // Black letters on paper.
    let row = 200 * 400;
    assert_eq!((pixels[row + 6], pixels[row + 2]), ([0, 0, 0, 255], [255, 255, 255, 255]));
}
