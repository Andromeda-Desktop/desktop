//! Links: made, pointed somewhere else and taken away, and what another program had there.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::links::{Goes, add, change, list, remove};
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::qpdf::Write;

fn empty(pages: usize) -> Doc {
    let surface = cairo::PdfSurface::for_stream(300.0, 400.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for _ in 0..pages {
        cr.show_page().unwrap();
    }
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

fn again(doc: &Doc) -> Doc {
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

fn web(address: &str) -> Goes {
    Goes::Address(address.to_owned())
}

const LINES: [[f64; 4]; 2] = [[20.0, 30.0, 200.0, 44.0], [20.0, 46.0, 90.0, 60.0]];

#[test]
fn a_link_over_two_lines_is_one() {
    let mut doc = empty(3);
    let id = add(&mut doc, 1, &LINES, &web("https://example.org/a")).unwrap();
    add(&mut doc, 1, &[[20.0, 100.0, 90.0, 120.0]], &web("https://example.org/b")).unwrap();
    let all = list(&doc, 1);
    assert_eq!(all.len(), 3);
    assert_eq!(all[0].area.map(f64::round), LINES[0]);
    assert_eq!(all[1].goes, web("https://example.org/a"));

    // Both lines go somewhere else, by either of them, and the other link does not. Also after a save.
    assert_eq!(change(&mut doc, all[1].id, &Goes::Page(2, Some(50.0))), Some(1));
    let mut doc = again(&doc);
    let all = list(&doc, 1);
    assert_eq!(all.iter().map(|l| l.goes.clone()).collect::<Vec<_>>(), [Goes::Page(2, Some(50.0)), Goes::Page(2, Some(50.0)), web("https://example.org/b")]);
    assert_eq!(remove(&mut doc, all[0].id), Some(1));
    assert_eq!(list(&doc, 1).len(), 1);
    doc.undo();
    assert_eq!(list(&doc, 1).len(), 3);
    assert_eq!(remove(&mut doc, 99_999), None);
    assert!(id > 0);
}

#[test]
fn an_address_with_other_letters_is_written_as_every_reader_takes_it() {
    let mut doc = empty(1);
    add(&mut doc, 0, &LINES[..1], &web("https://example.org/पुस्तक?a=b c")).unwrap();
    assert_eq!(list(&again(&doc), 0)[0].goes, web("https://example.org/%E0%A4%AA%E0%A5%81%E0%A4%B8%E0%A5%8D%E0%A4%A4%E0%A4%95?a=b%20c"));
}

#[test]
fn what_cannot_be_linked_changes_nothing() {
    let mut doc = empty(2);
    assert_eq!(add(&mut doc, 0, &LINES, &Goes::Page(7, None)), None);
    assert_eq!(add(&mut doc, 0, &LINES, &web("")), None);
    assert_eq!(add(&mut doc, 0, &LINES, &web("https://a\nb")), None);
    assert_eq!(add(&mut doc, 0, &[[400.0, 30.0, 500.0, 44.0]], &web("https://example.org/")), None);
    assert_eq!(add(&mut doc, 5, &LINES, &web("https://example.org/")), None);
    assert!(list(&doc, 0).is_empty());
}

#[test]
fn on_a_turned_page_a_link_lies_where_it_shows() {
    for turn in [90, 180, 270] {
        let mut doc = empty(1);
        let page = doc.pages()[0].id;
        doc.change(page, |d| d.set("Rotate", i64::from(turn)));
        doc.commit(Vec::new());
        add(&mut doc, 0, &LINES[..1], &Goes::Page(0, None)).unwrap();
        assert_eq!(list(&again(&doc), 0)[0].area.map(f64::round), LINES[0], "{turn}");
    }
}

#[test]
fn a_link_of_another_program_is_changed_and_keeps_its_look() {
    let mut doc = empty(2);
    let page = doc.pages()[0].id;
    // Inside the page's own list, as some programs write them, and beside a mark that is no link.
    let red = numbers(&[1.0, 0.0, 0.0]);
    let link = Dict::new()
        .with("Subtype", "Link")
        .with("Rect", numbers(&[20.0, 340.0, 200.0, 370.0]))
        .with("C", red.clone())
        .with("A", Dict::new().with("S", "URI").with("URI", Obj::text("help/start.html")));
    let link = doc.add(link);
    let note = doc.add(Dict::new().with("Subtype", "Text").with("Rect", numbers(&[0.0, 0.0, 9.0, 9.0])));
    doc.change(page, |d| d.set("Annots", vec![Obj::Ref(note), Obj::Ref(link)]));
    let root = doc.root_id();
    doc.change(root, |d| d.set("URI", Dict::new().with("Base", Obj::text("https://example.org/"))));
    doc.commit(Vec::new());
    assert_eq!(list(&doc, 0)[0].goes, web("https://example.org/help/start.html"));
    change(&mut doc, link.0, &Goes::Page(1, None)).unwrap();
    assert_eq!(list(&doc, 0)[0].goes, Goes::Page(1, Some(0.0)));
    assert_eq!(doc.get(link).dict().unwrap().get("C"), Some(&red));
    remove(&mut doc, link.0).unwrap();
    assert!(doc.get(note).dict().is_some());
}
