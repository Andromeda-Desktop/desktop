//! Pages put on sheets of one size, with what is on them.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::links::{self, Goes};
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::outline;
use andromeda_pdf::qpdf::{Decode, Write};
use andromeda_pdf::sized::{differs, resize, turned};
use andromeda_pdf::letters::letters;

const A4: (f64, f64) = (595.0, 842.0);

/// Pages of these sizes, each with a word at its middle.
fn pages(sizes: &[(f64, f64)]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(300.0, 400.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for &(w, h) in sizes {
        surface.set_size(w, h).unwrap();
        cr.move_to(w / 2.0, h / 2.0);
        cr.show_text("Middle").unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

fn again(doc: &Doc) -> Doc {
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

fn near(a: [f64; 4], b: [f64; 4]) {
    assert!(a.iter().zip(b).all(|(a, b)| (a - b).abs() < 0.6), "{a:?} is not {b:?}");
}

#[test]
fn every_page_gets_the_sheet_and_keeps_its_way() {
    let mut doc = pages(&[(300.0, 400.0), (842.0, 595.0), (1000.0, 500.0), (595.0, 842.0)]);
    assert!(resize(&mut doc, &[0, 1, 2, 3], A4, true));
    assert_eq!(doc.touched(), [0, 2]);
    let doc = again(&doc);
    let sizes: Vec<_> = doc.pages().iter().map(|p| (p.size().0.round(), p.size().1.round())).collect();
    assert_eq!(sizes, [(595.0, 842.0), (842.0, 595.0), (842.0, 595.0), (595.0, 842.0)]);
    // The word is still in the middle, and larger on the page that grew.
    for (i, by) in [(0, 595.0 / 300.0), (2, 842.0 / 1000.0)] {
        let (w, h) = sizes[i];
        let page = doc.pages()[i];
        let first = &letters(&doc, &page).all[0];
        assert!((first.x - w / 2.0).abs() < 1.0 && (first.y - h / 2.0).abs() < 1.0 && (first.size - 10.0 * by).abs() < 0.1, "{first:?}");
    }
}

#[test]
fn small_pages_grow_only_when_asked() {
    let mut doc = pages(&[(300.0, 400.0), (1190.0, 1684.0)]);
    links::add(&mut doc, 0, &[[10.0, 20.0, 110.0, 40.0]], &Goes::Page(1, None)).unwrap();
    links::add(&mut doc, 1, &[[100.0, 200.0, 300.0, 240.0]], &Goes::Page(0, None)).unwrap();
    assert!(resize(&mut doc, &[0, 1], A4, false));
    let doc = again(&doc);
    // In the middle of its sheet, as large as before; and at half its size.
    near(links::list(&doc, 0)[0].area, [157.5, 241.0, 257.5, 261.0]);
    near(links::list(&doc, 1)[0].area, [50.0, 100.0, 150.0, 120.0]);
}

#[test]
fn what_is_measured_on_a_page_goes_along() {
    let mut doc = pages(&[(300.0, 400.0), (300.0, 400.0)]);
    let page = doc.pages()[0].id;
    let mark = Dict::new()
        .with("Subtype", "Highlight")
        .with("Rect", numbers(&[0.0, 0.0, 300.0, 400.0]))
        .with("QuadPoints", numbers(&[0.0, 400.0, 300.0, 400.0, 0.0, 0.0, 300.0, 0.0]));
    let ink = Dict::new()
        .with("Subtype", "Ink")
        .with("Rect", numbers(&[0.0, 0.0, 300.0, 400.0]))
        .with("InkList", vec![numbers(&[150.0, 200.0, 0.0, 0.0])])
        .with("BS", Dict::new().with("W", 2));
    let field = Dict::new().with("Subtype", "Widget").with("Rect", numbers(&[0.0, 0.0, 30.0, 10.0])).with("DA", Obj::Str(b"/Helv 10 Tf 0 g".to_vec()));
    let ids = [mark, ink, field].map(|d| doc.add(d));
    doc.change(page, |d| d.set("Annots", ids.map(Obj::Ref).to_vec()));
    doc.commit(Vec::new());
    // A chapter half way down the first page, and one on a page that stays.
    let chapter = |at: usize| outline::Chapter { own: None, depth: 0, title: "One".into(), at: Some((at, Some(200.0))) };
    outline::write(&mut doc, &[chapter(0), chapter(1)]);
    assert!(resize(&mut doc, &[0], (600.0, 1000.0), true));
    // Twice as large, with 100 points of room above and below.
    let get = |i: usize| doc.get(ids[i]).dict().cloned().unwrap();
    assert_eq!(doc.numbers_at(&get(0), "Rect"), [0.0, 100.0, 600.0, 900.0]);
    assert_eq!(doc.numbers_at(&get(0), "QuadPoints"), [0.0, 900.0, 600.0, 900.0, 0.0, 100.0, 600.0, 100.0]);
    assert_eq!(doc.at(&get(1), "InkList").array().unwrap()[0], numbers(&[300.0, 500.0, 0.0, 100.0]));
    assert_eq!(doc.at(&doc.dict_at(&get(1), "BS"), "W").number(), Some(4.0));
    assert_eq!(doc.at(&get(2), "DA").string().unwrap(), b"/Helv 20 Tf 0 g ");
    let down: Vec<f64> = outline::read(&doc).iter().map(|c| c.at.unwrap().1.unwrap()).collect();
    assert_eq!(down, [500.0, 200.0]);
    doc.undo();
    assert_eq!(doc.pages()[0].size(), (300.0, 400.0));
    assert_eq!(outline::read(&doc)[0].at.unwrap().1, Some(200.0));
}

#[test]
fn contents_that_close_too_much_stay_in_place() {
    for (own, turn) in [("Q Q 1 0 0 rg 0 0 10 10 re f q", 0), ("q q 0 0 10 10 re f", 90)] {
        let mut doc = pages(&[(300.0, 400.0)]);
        let page = doc.pages()[0].id;
        let data = doc.add_stream(Dict::new(), own.as_bytes().to_vec());
        doc.change(page, |d| {
            d.set("Contents", data);
            d.set("Rotate", turn);
        });
        doc.commit(Vec::new());
        assert!(resize(&mut doc, &[0], A4, true));
        let dict = doc.get(page).dict().cloned().unwrap();
        let all: Vec<u8> = doc.at(&dict, "Contents").array().unwrap().iter().flat_map(|p| doc.data(p.id().unwrap(), Decode::General).unwrap()).collect();
        let all = String::from_utf8(all).unwrap();
        let count = |what: &str| all.split_whitespace().filter(|t| *t == what).count();
        assert_eq!(count("q"), count("Q"), "{all}");
        let mut open = 0;
        for token in all.split_whitespace() {
            open += i32::from(token == "q") - i32::from(token == "Q");
            assert!(open > 0 || token != "f", "drawn outside: {all}");
        }
    }
}

#[test]
fn sheets_that_are_none_change_nothing() {
    let mut doc = pages(&[(595.0, 842.0)]);
    assert!(!resize(&mut doc, &[0], A4, true));
    assert!(!resize(&mut doc, &[1], (300.0, 400.0), true));
    assert!(!resize(&mut doc, &[0], (0.0, 400.0), true));
    assert!(!resize(&mut doc, &[0], (f64::NAN, 400.0), true));
    assert!(!doc.undo().is_some_and(|p| !p.is_empty()));
    assert_eq!(turned((500.0, 300.0), A4), (842.0, 595.0));
    assert!(!differs((595.3, 841.9), A4));
}
