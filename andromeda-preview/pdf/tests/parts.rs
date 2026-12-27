//! A document in files that are small enough to send.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::pages::own_file;
use andromeda_pdf::parts::{Part, by_size};

/// Pages with a picture of this many thousand bytes each that cannot be packed smaller, and one that all share.
fn pages(sizes: &[usize], shared: usize) -> Doc {
    let mut n = 1_u64;
    let mut noise = |bytes: usize| -> cairo::ImageSurface {
        let side = i32::try_from((bytes / 3).isqrt()).unwrap();
        let mut picture = cairo::ImageSurface::create(cairo::Format::Rgb24, side, side).unwrap();
        for byte in picture.data().unwrap().iter_mut() {
            n = n.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1_442_695_040_888_963_407);
            *byte = (n >> 33) as u8;
        }
        picture
    };
    let surface = cairo::PdfSurface::for_stream(300.0, 400.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    let same = noise(shared * 1000);
    for &size in sizes {
        for picture in [&same, &noise(size * 1000)] {
            cr.set_source_surface(picture, 0.0, 0.0).unwrap();
            cr.paint().unwrap();
        }
        cr.show_page().unwrap();
    }
    drop((cr, same));
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

fn counts(parts: &[Part]) -> Vec<usize> {
    parts.iter().map(|p| p.count).collect()
}

#[test]
fn each_file_holds_as_many_pages_as_fit() {
    let doc = pages(&[30, 30, 30, 30, 90, 30, 10], 20);
    let parts = by_size(&doc, 118_000);
    // 20 + 3 x 30, then 20 + 30, 20 + 90 with no room for more, and the rest.
    assert_eq!(counts(&parts), [3, 1, 1, 2]);
    for part in &parts {
        let real = own_file(&doc, &(part.first..part.first + part.count).collect::<Vec<_>>()).unwrap().len();
        assert_eq!(part.bytes, real);
        assert!(real <= 118_000);
    }
}

#[test]
fn a_page_that_is_too_large_has_a_file_of_its_own() {
    let doc = pages(&[20, 200, 20, 20], 5);
    let parts = by_size(&doc, 100_000);
    assert_eq!(counts(&parts), [1, 1, 2]);
    assert!(parts[1].bytes > 200_000);
}

#[test]
fn a_document_that_is_small_enough_stays_one() {
    assert_eq!(counts(&by_size(&pages(&[10, 10], 5), 1_000_000)), [2]);
}
