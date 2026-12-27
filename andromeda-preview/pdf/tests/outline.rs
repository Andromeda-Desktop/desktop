//! The list of chapters: read, changed as a whole and taken back, and made from the headings on the pages.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::object::{Dict, Obj};
use andromeda_pdf::outline::{Chapter, Headings, read, write};
use andromeda_pdf::qpdf::Write;

type Line<'a> = (f64, bool, &'a str);

/// Pages with these lines, each with its size and whether it is bold.
fn book(pages: &[Vec<Line>]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(400.0, 600.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for page in pages {
        let mut y = 40.0;
        for (size, bold, text) in page {
            let weight = if *bold { cairo::FontWeight::Bold } else { cairo::FontWeight::Normal };
            cr.select_font_face("sans-serif", cairo::FontSlant::Normal, weight);
            cr.set_font_size(*size);
            y += size * 2.2;
            cr.move_to(40.0, y);
            cr.show_text(text).unwrap();
        }
        cr.show_page().unwrap();
    }
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

fn empty(pages: usize) -> Doc {
    book(&vec![vec![(10.0, false, "Some words.")]; pages])
}

fn new(depth: u32, title: &str, page: usize) -> Chapter {
    Chapter { own: None, depth, title: title.to_owned(), at: Some((page, None)) }
}

fn said(doc: &Doc) -> Vec<(u32, String, Option<usize>)> {
    read(doc).into_iter().map(|c| (c.depth, c.title, c.at.map(|a| a.0))).collect()
}

fn again(doc: &Doc) -> Doc {
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

#[test]
fn chapters_are_written_and_read_back() {
    let mut doc = empty(4);
    assert!(read(&doc).is_empty());
    let list = [new(0, "First", 0), new(1, "परिचय र उद्देश्य", 1), new(1, "Inside", 2), new(0, "Last", 3)];
    assert!(write(&mut doc, &list));
    let doc = again(&doc);
    let shown: Vec<_> = list.iter().map(|c| (c.depth, c.title.clone(), c.at.map(|a| a.0))).collect();
    assert_eq!(said(&doc), shown);
}

#[test]
fn a_place_on_the_page_is_kept_also_on_a_turned_one() {
    for turn in [0, 90, 180, 270] {
        let mut doc = empty(1);
        let page = doc.pages()[0].id;
        doc.change(page, |d| d.set("Rotate", i64::from(turn)));
        doc.commit(Vec::new());
        assert!(write(&mut doc, &[Chapter { at: Some((0, Some(123.0))), ..new(0, "Here", 0) }]));
        let at = read(&again(&doc))[0].at.unwrap().1.unwrap();
        assert!((at - 123.0).abs() < 0.1, "{turn}: {at}");
    }
}

#[test]
fn what_is_not_changed_keeps_what_it_has_and_undo_takes_all_back() {
    let mut doc = empty(3);
    write(&mut doc, &[new(0, "One", 0), new(1, "Two", 1), new(0, "Three", 2)]);
    let mut list = read(&doc);
    let red = Obj::Array(vec![Obj::Int(1), Obj::Int(0), Obj::Int(0)]);
    let ids: Vec<_> = list.iter().map(|c| c.own.unwrap()).collect();
    doc.change(ids[1], |d| d.set("C", red.clone()));
    // One that opens an address: it goes to no page here.
    let address = Dict::new().with("S", "URI").with("URI", Obj::text("https://example.org/"));
    doc.change(ids[2], |d| {
        d.remove("Dest");
        d.set("A", address.clone());
    });
    doc.commit(Vec::new());
    list = read(&doc);
    assert_eq!(list[2].at, None);
    let before = said(&doc);

    // The second moves to the end and gets another name, the first goes.
    let mut two = list[1].clone();
    two.title = "Renamed".into();
    let three = Chapter { depth: 0, ..list[2].clone() };
    assert!(write(&mut doc, &[three, Chapter { depth: 1, ..two }]));
    assert_eq!(said(&doc), [(0, "Three".into(), None), (1, "Renamed".into(), Some(1))]);
    assert_eq!(doc.get(ids[1]).dict().unwrap().get("C"), Some(&red));
    assert!(doc.get(ids[2]).dict().unwrap().get("A").is_some());
    assert!(doc.get(ids[0]).dict().is_none(), "what is gone stays in the file");

    doc.undo();
    assert_eq!(said(&doc), before);
}

#[test]
fn an_empty_list_leaves_none() {
    let mut doc = empty(2);
    write(&mut doc, &[new(0, "One", 0)]);
    assert!(write(&mut doc, &[]));
    assert!(read(&again(&doc)).is_empty());
    assert!(doc.root().get("Outlines").is_none());
}

#[test]
fn a_page_that_is_not_there_changes_nothing() {
    let mut doc = empty(2);
    write(&mut doc, &[new(0, "One", 0)]);
    assert!(!write(&mut doc, &[new(0, "Far", 7)]));
    assert_eq!(said(&doc).len(), 1);
}

#[test]
fn a_ring_of_chapters_ends() {
    let mut doc = empty(2);
    write(&mut doc, &[new(0, "One", 0), new(0, "Two", 1)]);
    let ids: Vec<_> = read(&doc).iter().map(|c| c.own.unwrap()).collect();
    doc.change(ids[1], |d| {
        d.set("Next", Obj::Ref(ids[0]));
        d.set("First", Obj::Ref(ids[1]));
    });
    doc.commit(Vec::new());
    assert_eq!(read(&doc).len(), 2);
}

fn found(doc: &Doc) -> Vec<(u32, String, usize)> {
    let mut headings = Headings::default();
    for page in 0..doc.pages().len() {
        headings.look(doc, page);
    }
    headings.chapters().into_iter().map(|c| (c.depth, c.title, c.at.unwrap().0)).collect()
}

const TEXT: [Line; 7] = [
    (10.0, false, "The library opens at ten in the morning on every day but"),
    (10.0, false, "Saturday, and whoever has a card may take five books home"),
    (10.0, false, "for three weeks. A book that comes back late costs a little"),
    (10.0, false, "for each day, and one that is lost is paid for in full by"),
    (10.0, false, "the reader who took it. The reading room is open to anyone"),
    (10.0, false, "who comes in, with a card or without one, until six in the"),
    (10.0, false, "evening, when the lamps are put out and the doors are shut."),
];

fn page<'a>(lines: &[Line<'a>]) -> Vec<Line<'a>> {
    // Each heading with the text under it.
    let mut out = vec![(8.0, false, "Rules of the library")];
    for line in lines {
        out.push(*line);
        out.extend(TEXT);
    }
    out
}

#[test]
fn headings_become_chapters() {
    let doc = book(&[
        vec![(28.0, true, "The library")],
        vec![(16.0, true, "Contents"), (10.0, false, "Opening 3"), (10.0, false, "Cards 3"), (10.0, false, "Lending 4"), (10.0, false, "Late books 4"), (10.0, false, "Reading 5"), (10.0, false, "Lamps 5")],
        page(&[(18.0, true, "Chapter 1 Opening"), (12.0, true, "Cards")]),
        page(&[(18.0, true, "Chapter 2 Lending"), (12.0, true, "Late books")]),
        page(&[(18.0, true, "Chapter 3 Reading"), (12.0, true, "Lamps")]),
    ]);
    let chapters = found(&doc);
    let shown: Vec<_> = chapters.iter().map(|(d, t, p)| (*d, t.as_str(), *p)).collect();
    assert_eq!(
        shown,
        [
            (0, "The library", 0),
            (0, "Contents", 1),
            (0, "Chapter 1 Opening", 2),
            (1, "Cards", 2),
            (0, "Chapter 2 Lending", 3),
            (1, "Late books", 3),
            (0, "Chapter 3 Reading", 4),
            (1, "Lamps", 4),
        ]
    );
}

#[test]
fn numbers_say_how_deep_a_heading_is() {
    let doc = book(&[
        page(&[(14.0, true, "1. Opening"), (12.0, true, "1.1 Cards")]),
        page(&[(12.0, true, "1.2 Late books"), (14.0, true, "2. Reading")]),
    ]);
    let depths: Vec<_> = found(&doc).into_iter().map(|c| (c.0, c.1)).collect();
    assert_eq!(depths, [(0, "1. Opening".into()), (1, "1.1 Cards".into()), (1, "1.2 Late books".into()), (0, "2. Reading".into())]);
}

#[test]
fn plain_text_has_no_chapters() {
    assert!(found(&book(&[TEXT.to_vec(), TEXT.to_vec()])).is_empty());
}
