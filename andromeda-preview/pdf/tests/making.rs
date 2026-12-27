//! A page without fields: its places are found, filled in, made into a form and changed.

use andromeda_pdf::blanks::{asks, find};
use andromeda_pdf::form::{self, CELLS, Kind, LINES, REQUIRED, Refused};
use andromeda_pdf::making::{Edge, Making, NEW, make, offered, remove, waits};
use andromeda_pdf::object::{Dict, Obj};
use andromeda_pdf::qpdf::Write;
use andromeda_pdf::Doc;

/// A page of 400 by 300 points, turned by `turn`, written in Times.
fn page(content: &str, turn: u32) -> Doc {
    let mut out = b"%PDF-1.7\n".to_vec();
    let mut at = Vec::new();
    let objects = [
        "<< /Type /Catalog /Pages 2 0 R >>".to_owned(),
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>".to_owned(),
        format!("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Rotate {turn} /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>"),
        format!("<< /Length {} >>\nstream\n{content}\nendstream", content.len()),
        "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman /Encoding /WinAnsiEncoding >>".to_owned(),
    ];
    for (i, o) in objects.iter().enumerate() {
        at.push(out.len());
        out.extend_from_slice(format!("{} 0 obj\n{o}\nendobj\n", i + 1).as_bytes());
    }
    let xref = out.len();
    out.extend_from_slice(format!("xref\n0 {}\n0000000000 65535 f \n", at.len() + 1).as_bytes());
    for a in at {
        out.extend_from_slice(format!("{a:010} 00000 n \n").as_bytes());
    }
    out.extend_from_slice(format!("trailer\n<< /Root 1 0 R /Size 6 >>\nstartxref\n{xref}\n%%EOF").as_bytes());
    Doc::open(out, b"").unwrap()
}

/// A dotted line, a drawn line, four cells for digits, two boxes to tick, two dots of a question and a small table.
const FORM: &str = "BT /F1 11 Tf 20 270 Td (Name: ..................................) Tj ET \
    BT /F1 11 Tf 20 250 Td (Address:) Tj ET 0.7 w 70 248 m 300 248 l S \
    BT /F1 11 Tf 20 225 Td (Code) Tj ET 60 220 14 14 re 74 220 14 14 re 88 220 14 14 re 102 220 14 14 re S \
    20 196 9 9 re S BT /F1 11 Tf 34 197 Td (Married) Tj ET 120 196 9 9 re S BT /F1 11 Tf 134 197 Td (Single) Tj ET \
    20 100 120 20 re 140 100 160 20 re 20 80 120 20 re 140 80 160 20 re S \
    BT /F1 11 Tf 24 106 Td (Phone) Tj 0 -20 Td (Mail) Tj ET \
    BT /F1 11 Tf 20 40 Td (Signature: ............................) Tj ET";

fn new(kind: Kind, area: [f64; 4], label: &str) -> Making {
    Making {
        page: 0, area, kind, flags: 0, longest: 0, label: label.into(), options: Vec::new(), group: 0, edge: Edge::None, value: None,
    }
}

fn from(f: &form::Field) -> Making {
    Making { page: f.page, flags: f.flags, longest: f.longest, options: f.options.clone(), group: f.group, ..new(f.kind, f.area, &f.label) }
}

fn saved(doc: &Doc) -> Doc {
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

#[test]
fn a_page_says_where_it_wants_to_be_written_on() {
    let doc = page(FORM, 0);
    let found = find(&doc, &doc.pages()[0]);
    let all: Vec<(&str, Kind, u32, u32)> = found.iter().map(|b| (b.label.as_str(), b.kind, b.flags, b.longest)).collect();
    assert_eq!(
        all,
        [
            ("Name", Kind::Text, 0, 0),
            ("Address", Kind::Text, 0, 0),
            ("Code", Kind::Text, CELLS, 4),
            ("Married", Kind::Check, 0, 0),
            ("Single", Kind::Check, 0, 0),
            ("Phone", Kind::Text, 0, 0),
            ("Mail", Kind::Text, 0, 0),
            ("Signature", Kind::Signature, 0, 0),
        ]
    );
    assert!(asks(&found));
    // On the line, not over the words before it.
    let [x0, y0, x1, y1] = found[1].area;
    assert!(x0 >= 60.0 && (x1 - 300.0).abs() < 2.0 && y0 < 45.0 && (49.0..54.0).contains(&y1), "{:?}", found[1].area);

    let letter = page("BT /F1 11 Tf 20 250 Td (Dear Asha,) Tj 0 -20 Td (thank you for the flowers.) Tj ET 20 150 m 380 150 l S", 0);
    let found = find(&letter, &letter.pages()[0]);
    assert!(!asks(&found), "{found:?}");
}

#[test]
fn a_place_becomes_a_field_when_it_is_filled_in() {
    let mut doc = page(FORM, 0);
    let (places, form_like) = offered(&doc, 0);
    assert!(form_like && waits(&doc));
    assert_eq!(places.len(), 8);
    assert!(places.iter().all(|p| p.id >= NEW && (p.kind != Kind::Text || p.size > 7.0 && p.size <= 11.5)));
    let name = Making { value: Some("Asha Rai, आशा राई".into()), ..from(&places[0]) };
    let (ids, pages) = make(&mut doc, &[(0, name)], false).unwrap();
    assert_eq!((ids.len(), pages.as_slice()), (1, &[0][..]));
    // The others still wait, under the numbers they had.
    let (left, _) = offered(&doc, 0);
    assert_eq!(left.iter().map(|p| p.id).collect::<Vec<_>>(), places[1..].iter().map(|p| p.id).collect::<Vec<_>>());

    let mut again = saved(&doc);
    let fields = form::fields(&again);
    assert_eq!((fields.len(), fields[0].value.as_str(), fields[0].label.as_str()), (1, "Asha Rai, आशा राई", "Name"));
    assert!(waits(&again), "whoever opens the file again goes on with it");
    // One step back, and it is the page it was.
    assert!(doc.undo().is_some() && doc.undo().is_none());
    assert_eq!((form::fields(&doc).len(), offered(&doc, 0).0.len()), (0, 8));

    // Made into a form, it shows only its fields.
    make(&mut again, &[(0, from(&left[0]))], true).unwrap();
    assert!(!waits(&again) && !waits(&saved(&again)));
}

#[test]
fn a_form_opens_filled_in_and_empty_in_every_program() {
    let mut doc = page(FORM, 0);
    let all: Vec<(u32, Making)> = offered(&doc, 0).0.iter().map(|p| (0, from(p))).collect();
    let (ids, _) = make(&mut doc, &all, true).unwrap();
    form::fill(&mut doc, ids[2], "4821").unwrap();
    form::fill(&mut doc, ids[3], "x").unwrap();
    let doc = saved(&doc);
    let form = doc.dict_at(&doc.root(), "AcroForm");
    assert!(doc.dict_at(&doc.dict_at(&form, "DR"), "Font").has("Helv"));
    let mut names = Vec::new();
    for id in doc.at(&form, "Fields").array().unwrap() {
        let object = doc.get(id.id().unwrap());
        let field = object.dict().unwrap();
        names.push(doc.text_at(field, "T").unwrap());
        assert!(field.is("Subtype", "Widget") && field.has("P") && field.has("Rect"));
        if field.is("FT", "Tx") {
            // The page is in Times, so the answers are too.
            assert!(doc.at(field, "DA").string().unwrap().starts_with(b"/TiRo "), "{field:?}");
        }
        if !field.is("FT", "Sig") {
            assert!(doc.dict_at(field, "AP").has("N"), "{field:?}");
        }
    }
    assert_eq!(names, ["Name", "Address", "Code", "Married", "Single", "Phone", "Mail", "Signature"]);
    let values: Vec<String> = form::fields(&doc).into_iter().map(|f| f.value).collect();
    assert_eq!(values, ["", "", "4821", "1", "", "", "", ""]);
}

#[test]
fn a_field_moves_and_becomes_another_kind_and_keeps_what_it_can() {
    let mut doc = page("BT /F1 11 Tf 20 250 Td (Colour) Tj ET", 0);
    let (ids, _) = make(&mut doc, &[(0, Making { value: Some("Asha".into()), ..new(Kind::Text, [100.0, 30.0, 250.0, 48.0], "Name") })], true).unwrap();
    let name = ids[0];
    let now = |doc: &Doc| form::fields(doc).into_iter().find(|f| f.id == name).unwrap();
    let moved = Making { area: [120.0, 60.0, 300.0, 110.0], flags: LINES | REQUIRED, label: "Full name".into(), ..from(&now(&doc)) };
    make(&mut doc, &[(name, moved.clone())], true).unwrap();
    let f = now(&doc);
    assert_eq!((f.value.as_str(), f.label.as_str(), f.flags), ("Asha", "Full name", LINES | REQUIRED));
    assert!(f.area.iter().zip(moved.area).all(|(a, b)| (a - b).abs() < 0.02));

    let choice = Making { kind: Kind::Choice, flags: 0, options: vec!["Red".into(), "निलो".into()], ..moved };
    make(&mut doc, &[(name, choice)], true).unwrap();
    form::fill(&mut doc, name, "निलो").unwrap();
    let doc = saved(&doc);
    let f = &form::fields(&doc)[0];
    assert_eq!((form::fields(&doc).len(), f.kind, f.value.as_str(), f.options.len(), f.label.as_str()), (1, Kind::Choice, "निलो", 2, "Full name"));
}

#[test]
fn a_choice_keeps_what_its_options_stand_for() {
    let mut doc = page(FORM, 0);
    let choice = Making { options: vec!["Red".into(), "Blue".into()], ..new(Kind::Choice, [200.0, 130.0, 330.0, 148.0], "Colour") };
    let (ids, _) = make(&mut doc, &[(0, choice)], true).unwrap();
    let pair = |kept: &str, shown: &str| Obj::Array(vec![Obj::text(kept), Obj::text(shown)]);
    doc.change((ids[0], 0), |d| d.set("Opt", vec![pair("r", "Red"), pair("b", "Blue")]));
    doc.commit(vec![0]);
    form::fill(&mut doc, ids[0], "Blue").unwrap();
    let f = form::fields(&doc).remove(0);
    let more = Making { area: [210.0, 130.0, 340.0, 148.0], options: vec!["Red".into(), "Blue".into(), "Green".into()], ..from(&f) };
    make(&mut doc, &[(ids[0], more)], true).unwrap();
    let f = form::fields(&doc).remove(0);
    assert_eq!((f.value.as_str(), f.options.len()), ("Blue", 3));
    assert_eq!(doc.at(doc.get((ids[0], 0)).dict().unwrap(), "Opt").array().unwrap()[1], pair("b", "Blue"));
}

#[test]
fn one_answer_to_a_question() {
    let mut doc = page("BT /F1 11 Tf 20 250 Td (Yes   No   Maybe) Tj ET", 0);
    let dot = |x: f64, group: u32| Making { group, edge: Edge::Open, ..new(Kind::Radio, [x, 60.0, x + 12.0, 72.0], "") };
    let (ids, _) = make(&mut doc, &[(0, dot(20.0, NEW)), (0, dot(60.0, NEW)), (0, dot(200.0, NEW + 1))], true).unwrap();
    let group = |doc: &Doc, i: usize| form::fields(doc).iter().find(|f| f.id == ids[i]).unwrap().group;
    assert!(group(&doc, 0) == group(&doc, 1) && group(&doc, 0) != group(&doc, 2));
    // A tick joins it, and the question it leaves behind is gone.
    let question = group(&doc, 0);
    make(&mut doc, &[(ids[2], dot(100.0, question))], true).unwrap();
    assert_eq!(group(&doc, 2), question);
    let form_now = doc.dict_at(&doc.root(), "AcroForm");
    assert_eq!(doc.at(&form_now, "Fields").array().unwrap().len(), 1);
    let on = |doc: &Doc| form::fields(doc).iter().map(|f| f.value.len()).collect::<Vec<_>>();
    for (i, want) in [(0, [1, 0, 0]), (2, [0, 0, 1]), (1, [0, 1, 0])] {
        form::fill(&mut doc, ids[i], "x").unwrap();
        assert_eq!(on(&doc), want);
        assert_eq!(on(&saved(&doc)), want);
    }
    // Two of them go, and then the last with its question.
    assert_eq!(remove(&mut doc, &ids[..2]), [0]);
    assert_eq!(form::fields(&doc).len(), 1);
    remove(&mut doc, &ids[2..]);
    let form_now = doc.dict_at(&doc.root(), "AcroForm");
    assert!(form::fields(&doc).is_empty() && doc.at(&form_now, "Fields").array().unwrap().is_empty());
    let object = doc.get(doc.pages()[0].id);
    assert!(doc.at(object.dict().unwrap(), "Annots").array().unwrap().is_empty());
}

#[test]
fn a_line_is_drawn_only_where_the_page_has_none() {
    let mut doc = page(FORM, 0);
    let field = |area, kind| (0, Making { edge: Edge::Open, ..new(kind, area, "") });
    let all = [
        field([70.0, 36.0, 300.0, 51.0], Kind::Text),    // on the line of the address
        field([142.0, 182.0, 298.0, 198.0], Kind::Text), // in the table
        field([200.0, 130.0, 330.0, 148.0], Kind::Text),
        field([20.0, 95.0, 29.0, 104.0], Kind::Check),
        field([350.0, 95.0, 362.0, 107.0], Kind::Check),
    ];
    let (ids, _) = make(&mut doc, &all, true).unwrap();
    let edges: Vec<bool> = ids.iter().map(|id| doc.dict_at(doc.get((*id, 0)).dict().unwrap(), "MK").has("BC")).collect();
    assert_eq!(edges, [false, false, true, false, true]);
    // And each is called what the page calls it.
    let labels: Vec<String> = form::fields(&doc).into_iter().map(|f| f.label).collect();
    assert_eq!(labels[..2], ["Address", "Phone"]);
}

#[test]
fn a_turned_page_and_a_place_outside_it() {
    let mut doc = page("BT /F1 11 Tf 20 250 Td (x) Tj ET", 90);
    let area = [30.0, 40.0, 150.0, 60.0];
    make(&mut doc, &[(0, Making { value: Some("Asha".into()), ..new(Kind::Text, area, "Name") })], true).unwrap();
    let f = &form::fields(&saved(&doc))[0];
    assert!(f.area.iter().zip(area).all(|(a, b)| (a - b).abs() < 0.02), "{:?}", f.area);
    // Nothing of an edit stays when one of its fields has no place.
    let bad = [(0, new(Kind::Text, area, "One")), (0, new(Kind::Text, [500.0, 20.0, 600.0, 40.0], "Two"))];
    assert_eq!(make(&mut doc, &bad, true), Err(Refused::Unknown));
    assert_eq!(make(&mut doc, &[(9999, new(Kind::Text, area, "One"))], true), Err(Refused::Unknown));
    assert_eq!(make(&mut doc, &[(0, new(Kind::Text, [f64::NAN, 0.0, 10.0, 10.0], ""))], true), Err(Refused::Unknown));
    assert_eq!(form::fields(&doc).len(), 1);
    assert_eq!(remove(&mut doc, &[9999]), [0; 0]);
}

#[test]
fn a_form_of_its_own_is_left_as_it_is() {
    let mut doc = page(FORM, 0);
    let field = doc.add(
        Dict::new().with("Subtype", "Widget").with("FT", "Tx").with("T", Obj::text("own"))
            .with("Rect", andromeda_pdf::object::numbers(&[300.0, 200.0, 380.0, 220.0])),
    );
    let page_id = doc.pages()[0].id;
    doc.change(page_id, |d| d.set("Annots", vec![Obj::Ref(field)]));
    let root = doc.root_id();
    doc.change(root, |d| d.set("AcroForm", Dict::new().with("Fields", vec![Obj::Ref(field)])));
    doc.commit(vec![0]);
    assert!(!waits(&doc));
    let (_, pages) = make(&mut doc, &[(0, new(Kind::Text, [200.0, 130.0, 330.0, 148.0], "own"))], true).unwrap();
    assert_eq!(pages, [0]);
    let names: Vec<String> = form::fields(&doc).into_iter().map(|f| f.id).filter_map(|id| doc.text_at(doc.get((id, 0)).dict().unwrap(), "T")).collect();
    assert_eq!(names, ["own", "own 2"]);
}
