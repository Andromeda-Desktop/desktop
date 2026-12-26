//! Edits on small files of our own: what another reader sees after them, and that undo leaves nothing behind.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::form::{self, Kind};
use andromeda_pdf::marks::{self, New, Picture};
use andromeda_pdf::near::Type;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::qpdf::{Protect, Write};

/// One page of 300 x 200 points, turned by `turns` quarters, with "Hello" on it.
fn page(turns: i64) -> Vec<u8> {
    let surface = cairo::PdfSurface::for_stream(300.0, 200.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    cr.move_to(20.0, 50.0);
    cr.show_text("Hello").unwrap();
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let mut doc = Doc::open(bytes, b"").unwrap();
    let id = doc.pages()[0].id;
    doc.change(id, |d| d.set("Rotate", turns * 90));
    doc.commit(vec![0]);
    doc.save(&Write::default()).unwrap()
}

/// A form with a name, a total of two prices, a check box and a question with two answers.
fn a_form() -> Vec<u8> {
    let mut doc = Doc::open(page(0), b"").unwrap();
    let page = doc.pages()[0].id;
    let mut all = Vec::new();
    let mut field = |doc: &mut Doc, name: &str, y: f64, dict: Dict| {
        let dict = dict
            .with("Subtype", "Widget")
            .with("T", Obj::text(name))
            .with("Rect", numbers(&[100.0, y, 280.0, y + 16.0]))
            .with("DA", Obj::text("/Helv 0 Tf 0 0 1 rg"));
        let id = doc.add(dict);
        all.push(Obj::Ref(id));
        id
    };
    let script = |text: &str| Dict::new().with("S", "JavaScript").with("JS", Obj::text(text));
    let text = || Dict::new().with("FT", "Tx");
    field(&mut doc, "name", 170.0, text().with("TU", Obj::text("Your name")));
    field(&mut doc, "price.a", 150.0, text());
    field(&mut doc, "price.b", 130.0, text());
    let total = field(&mut doc, "total", 110.0, text().with("Ff", 1).with(
        "AA",
        Dict::new()
            .with("C", script(r#"AFSimple_Calculate("SUM", new Array("price"));"#))
            .with("F", script(r#"AFNumber_Format(2, 0, 0, 0, "Rs ", true);"#)),
    ));
    field(&mut doc, "agree", 90.0, Dict::new().with("FT", "Btn"));
    let parent = doc.add(Dict::new());
    let mut kids = Vec::new();
    for (i, state) in ["yes", "no"].iter().enumerate() {
        let looks = doc.add_stream(Dict::new().with("Subtype", "Form").with("BBox", numbers(&[0.0, 0.0, 10.0, 10.0])), Vec::new());
        let x = 100.0 + 20.0 * i as f64;
        kids.push(Obj::Ref(doc.add(
            Dict::new()
                .with("Subtype", "Widget")
                .with("Parent", parent)
                .with("Rect", numbers(&[x, 70.0, x + 10.0, 80.0]))
                .with("AS", "Off")
                .with("AP", Dict::new().with("N", Dict::new().with(state, looks).with("Off", looks))),
        )));
    }
    all.push(Obj::Ref(parent));
    doc.set(parent, Dict::new().with("FT", "Btn").with("Ff", 1 << 15).with("T", Obj::text("come")).with("Kids", kids.clone()));
    let boxes: Vec<Obj> = all.iter().filter(|v| v.id() != Some(parent)).cloned().chain(kids).collect();
    doc.change(page, |d| d.set("Annots", boxes));
    let form = Dict::new().with("Fields", all).with("CO", vec![Obj::Ref(total)]).with("NeedAppearances", true);
    let root = doc.root_id();
    doc.change(root, |d| d.set("AcroForm", form));
    doc.commit(vec![0]);
    doc.save(&Write::default()).unwrap()
}

fn poppler(bytes: &[u8]) -> poppler::Document {
    poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap()
}

fn read(bytes: &[u8]) -> String {
    poppler(bytes).page(0).unwrap().text().map(|t| t.to_string()).unwrap_or_default()
}

/// The operators that draw a field's box.
fn looks(doc: &Doc, label: &str) -> String {
    let object = doc.get((field(doc, label).id, 0));
    let id = doc.dict_at(object.dict().unwrap(), "AP").get("N").and_then(Obj::id).unwrap();
    String::from_utf8_lossy(&doc.data(id, andromeda_pdf::qpdf::Decode::General).unwrap()).into_owned()
}

/// The box of the ink on the page as shown, at 1 pixel per point.
fn ink(bytes: &[u8]) -> [i32; 4] {
    ink_of(bytes, 90)
}

/// `pale`: a thin line covers no pixel whole.
fn ink_of(bytes: &[u8], pale: u8) -> [i32; 4] {
    let page = poppler(bytes).page(0).unwrap();
    let (w, h) = page.size();
    let (w, h) = (w as i32, h as i32);
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, w, h).unwrap();
    {
        let cr = cairo::Context::new(&surface).unwrap();
        cr.set_source_rgb(1.0, 1.0, 1.0);
        cr.paint().unwrap();
        page.render(&cr);
    }
    let stride = surface.stride();
    let data = surface.data().unwrap();
    let mut out = [i32::MAX, i32::MAX, 0, 0];
    for y in 0..h {
        for x in 0..w {
            let at = (y * stride + x * 4) as usize;
            // Red strokes only: the words of the page are black.
            if data[at + 2] > 180 && data[at] < pale && data[at + 2] - data[at] > 50 {
                out = [out[0].min(x), out[1].min(y), out[2].max(x), out[3].max(y)];
            }
        }
    }
    out
}

fn field(doc: &Doc, label: &str) -> form::Field {
    form::fields(doc).into_iter().find(|f| f.label == label).unwrap_or_else(|| panic!("no field {label}"))
}

#[test]
fn a_form_fills_in_and_adds_up() {
    let mut doc = Doc::open(a_form(), b"").unwrap();
    let name = field(&doc, "Your name");
    assert_eq!((name.kind, name.rgb, name.area), (Kind::Text, 0xff, [100.0, 14.0, 280.0, 30.0]));
    form::fill(&mut doc, name.id, "Asha Rai").unwrap();
    for (label, value) in [("price.a", "1,200"), ("price.b", "34.5")] {
        let id = field(&doc, label).id;
        assert_eq!(form::fill(&mut doc, id, value), Ok(vec![0]));
    }
    let total = field(&doc, "total");
    assert_eq!(total.value, "1234.5");
    assert_eq!(form::fill(&mut doc, total.id, "9"), Err(form::Refused::ReadOnly));
    for (label, shown) in [("Your name", "(Asha Rai) Tj"), ("price.a", "(1,200) Tj"), ("total", "(Rs 1,234.50) Tj")] {
        assert!(looks(&doc, label).contains(shown), "{shown} in {}", looks(&doc, label));
    }
    // Every reader draws our looks now, and not its own.
    assert!(!doc.dict_at(&doc.root(), "AcroForm").has("NeedAppearances"));
    let saved = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
    assert_eq!(field(&saved, "total").value, "1234.5");
}

#[test]
fn nepali_goes_in_as_letters_that_can_be_read_back() {
    let mut doc = Doc::open(a_form(), b"").unwrap();
    let id = field(&doc, "Your name").id;
    form::fill(&mut doc, id, "क्षेत्र काठमाडौं").unwrap();
    assert_eq!(field(&doc, "Your name").value, "क्षेत्र काठमाडौं");
    let saved = doc.save(&Write::default()).unwrap();
    let again = Doc::open(saved, b"").unwrap();
    let id = field(&again, "Your name").id;
    let object = again.get((id, 0));
    let look = again.dict_at(&again.dict_at(object.dict().unwrap(), "AP"), "N");
    let inner = again.dict_at(&again.dict_at(&again.dict_at(&look, "Resources"), "XObject"), "Text");
    let fonts = again.dict_at(&again.dict_at(&inner, "Resources"), "Font");
    assert!(!fonts.0.is_empty(), "the letters' font is in the file");
}

#[test]
fn questions_have_one_answer() {
    let mut doc = Doc::open(a_form(), b"").unwrap();
    let answers = |doc: &Doc| {
        form::fields(doc).into_iter().filter(|f| f.kind == Kind::Radio).map(|f| (f.id, f.value)).collect::<Vec<_>>()
    };
    let ids: Vec<u32> = answers(&doc).into_iter().map(|a| a.0).collect();
    form::fill(&mut doc, ids[0], "1").unwrap();
    form::fill(&mut doc, ids[1], "1").unwrap();
    assert_eq!(answers(&doc).into_iter().map(|a| a.1).collect::<Vec<_>>(), ["", "1"]);
    let agree = field(&doc, "agree").id;
    form::fill(&mut doc, agree, "1").unwrap();
    assert_eq!(field(&doc, "agree").value, "1");
    doc.undo().unwrap();
    assert_eq!(field(&doc, "agree").value, "");
    form::clear(&mut doc).unwrap();
    assert_eq!(answers(&doc).into_iter().map(|a| a.1).collect::<Vec<_>>(), ["", ""]);
}

#[test]
fn marks_land_where_they_are_put_on_a_turned_page() {
    for turns in 0..4 {
        let mut doc = Doc::open(page(turns), b"").unwrap();
        let (w, h) = doc.pages()[0].size();
        assert_eq!((w, h), if turns % 2 == 1 { (200.0, 300.0) } else { (300.0, 200.0) });
        let stroke = vec![vec![(40.0, 100.0), (90.0, 100.0), (90.0, 120.0)]];
        marks::add(&mut doc, 0, &New::Ink(&stroke, 2.0), 0x00ff_0000).unwrap();
        let near = |a: [i32; 4], b: [i32; 4]| a.iter().zip(b).all(|(a, b)| (a - b).abs() <= 1);
        let got = ink(doc.current().as_ref());
        assert!(near(got, [39, 99, 90, 120]), "ink at {turns} turns: {got:?}");
        doc.undo().unwrap();
        // The left half of the picture is red: it must stay on the left as the page shows.
        let picture = Picture { width: 2, height: 1, rgb: vec![255, 0, 0, 0, 0, 0], alpha: vec![255, 0] };
        let id = marks::add(&mut doc, 0, &New::Stamp([20.0, 140.0, 80.0, 160.0], &picture), 0).unwrap();
        let got = ink(doc.current().as_ref());
        assert!(got[0] >= 19 && got[2] <= 55 && got[1] >= 138 && got[3] <= 161 && got[2] - got[0] > 15, "stamp at {turns}: {got:?}");
        let area = marks::list(&mut doc, 0)[0].area;
        assert!(area.iter().zip([20.0, 140.0, 80.0, 160.0]).all(|(a, b)| (a - b).abs() < 0.01), "{area:?}");
        marks::place(&mut doc, id, [100.0, 140.0, 160.0, 160.0]).unwrap();
        assert!(ink(doc.current().as_ref())[0] >= 99);
    }
}

#[test]
fn marks_change_and_go() {
    let mut doc = Doc::open(page(0), b"").unwrap();
    let line = [[20.0, 30.0, 80.0, 55.0]];
    let id = marks::add(&mut doc, 0, &New::Words(marks::Kind::Highlight, &line), 0x00ff_d400).unwrap();
    marks::recolor(&mut doc, id, 0x0012_3456).unwrap();
    assert_eq!(marks::list(&mut doc, 0)[0].rgb, 0x0012_3456);
    let note = marks::add(&mut doc, 0, &New::Note((200.0, 40.0), "मिति हेर"), 0x00ff_d400).unwrap();
    assert_eq!(marks::words(&doc, note).unwrap().0, "मिति हेर");
    let typed = marks::add(&mut doc, 0, &New::Text((20.0, 110.0), "Paid", &Type::default()), 0).unwrap();
    assert!(read(doc.current().as_ref()).contains("Hello"));
    assert_eq!(marks::list(&mut doc, 0).len(), 3);
    // Typed words keep their place, their size on the page and their colour when they change.
    marks::recolor(&mut doc, typed, 0x0012_3456).unwrap();
    let area = marks::list(&mut doc, 0)[2].area;
    let twice = [area[0], area[1], area[0] + 2.0 * (area[2] - area[0]), area[1] + 2.0 * (area[3] - area[1])];
    marks::place(&mut doc, typed, twice);
    let baseline = marks::typed(&doc, typed).unwrap().1;
    let before = doc.edits();
    let (_, typed) = marks::rewrite(&mut doc, typed, "Not paid", None).unwrap();
    assert_eq!(doc.edits(), before + 1);
    let now = marks::list(&mut doc, 0)[2].clone();
    assert_eq!((now.id, now.rgb), (typed, 0x0012_3456));
    assert!((marks::typed(&doc, typed).unwrap().1 - baseline).abs() < 0.01);
    assert!((now.area[0] - area[0] - marks::PAD).abs() < 0.01, "the first letter moved");
    assert!((marks::letter_size(&doc, typed).unwrap() - 24.0).abs() < 0.1);
    assert_eq!(marks::rewrite(&mut doc, note, "भोलि", None).unwrap(), (0, note));
    assert_eq!(marks::words(&doc, note).unwrap().0, "भोलि");
    assert_eq!(marks::remove(&mut doc, note), Some(0));
    assert_eq!(marks::remove(&mut doc, note), None);
    assert_eq!(marks::list(&mut doc, 0).iter().map(|m| m.id).collect::<Vec<_>>(), [id, typed]);
    // What was taken out is not in the saved file any more, in any form.
    let saved = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
    for n in 1..100 {
        let object = saved.get((n, 0));
        assert!(object.dict().is_none_or(|d| !d.is("Subtype", "Text")), "the note is still there");
    }
}

#[test]
fn undo_and_redo_are_exact() {
    let first = page(0);
    let mut doc = Doc::open(first.clone(), b"").unwrap();
    assert_eq!(doc.current().as_ref(), first);
    for i in 0..3 {
        marks::add(&mut doc, 0, &New::Note((20.0 * f64::from(i), 40.0), "x"), 0).unwrap();
    }
    let three = doc.current();
    doc.undo();
    doc.undo();
    assert_eq!(marks::list(&mut doc, 0).len(), 1);
    doc.redo();
    doc.redo();
    assert!(doc.redo().is_none());
    assert_eq!(doc.current().as_ref(), three.as_ref());
    while doc.undo().is_some() {}
    assert_eq!(doc.current().as_ref(), first);
}

#[test]
fn a_locked_file_keeps_its_lock_or_gets_another() {
    let mut doc = Doc::open(page(0), b"").unwrap();
    marks::add(&mut doc, 0, &New::Text((20.0, 100.0), "Paid", &Type::default()), 0).unwrap();
    let locked = doc.save(&Write { pack: true, protect: Protect::Password("गोप्य 1") }).unwrap();
    assert!(matches!(Doc::open(locked.clone(), b""), Err(andromeda_pdf::Error::Password)));
    let mut doc = Doc::open(locked, "गोप्य 1".as_bytes()).unwrap();
    assert!(doc.encrypted());
    marks::add(&mut doc, 0, &New::Text((20.0, 120.0), "Twice", &Type::default()), 0).unwrap();
    let kept = doc.save(&Write::default()).unwrap();
    assert!(matches!(Doc::open(kept.clone(), b"wrong"), Err(andromeda_pdf::Error::Password)));
    assert!(Doc::open(kept, "गोप्य 1".as_bytes()).is_ok());
    let open = doc.save(&Write { pack: false, protect: Protect::Open }).unwrap();
    assert!(Doc::open(open, b"").is_ok());
}

#[test]
fn broken_files_do_not_take_the_program_down() {
    let good = a_form();
    for cut in [0, 10, good.len() / 2, good.len() - 30] {
        if let Ok(doc) = Doc::open(good[..cut].to_vec(), b"") {
            let _ = (doc.pages().len(), form::fields(&doc).len());
        }
    }
    assert!(Doc::open(b"not a file".to_vec(), b"").is_err());
}

#[test]
fn lines_and_shapes_show_where_they_are_put() {
    for turns in 0..4 {
        let mut doc = Doc::open(page(turns), b"").unwrap();
        let (w, h) = doc.pages()[0].size();
        // Under the blank half: only the mark's own ink counts.
        let line = [[20.0, h - 40.0, 100.0, h - 20.0]];
        for (kind, high) in [(marks::Kind::Underline, h - 22.0), (marks::Kind::Strike, h - 28.0)] {
            let id = marks::add(&mut doc, 0, &New::Words(kind, &line), 0x00ff_0000).unwrap();
            let [x0, y0, x1, y1] = ink_of(&doc.save(&Write::default()).unwrap(), 200);
            assert!(x0 <= 20 && x1 >= 99 && f64::from(y0) < high && f64::from(y1) > high - 1.0 && y1 - y0 < 4, "{turns} {kind:?} {x0} {y0} {x1} {y1}");
            let mark = &marks::list(&mut doc, 0)[0];
            assert_eq!((mark.kind, mark.rgb, mark.ends), (kind, 0x00ff_0000, None));
            marks::recolor(&mut doc, id, 0x00ee_0000).unwrap();
            assert_eq!(ink_of(&doc.save(&Write::default()).unwrap(), 200), [x0, y0, x1, y1]);
            marks::remove(&mut doc, id).unwrap();
        }
        for kind in [marks::Kind::Arrow, marks::Kind::Line, marks::Kind::Square, marks::Kind::Circle] {
            let ends = [w - 80.0, h - 20.0, w - 20.0, h - 50.0];
            let id = marks::add(&mut doc, 0, &New::Shape(kind, ends, 2.0), 0x00ff_0000).unwrap();
            let seen = ink_of(&doc.save(&Write::default()).unwrap(), 200);
            for (seen, there) in seen.iter().zip([w - 80.0, h - 50.0, w - 20.0, h - 20.0]) {
                assert!((f64::from(*seen) - there).abs() < 8.0, "{turns} {kind:?} {seen} {there}");
            }
            let mark = marks::list(&mut doc, 0)[0].clone();
            assert_eq!(mark.kind, kind);
            let has = mark.ends.unwrap();
            if matches!(kind, marks::Kind::Arrow | marks::Kind::Line) {
                assert!(has.iter().zip(ends).all(|(a, b)| (a - b).abs() < 0.01), "{has:?}");
            }
            let back = [has[0] - 100.0, has[1] - 50.0, has[2] - 100.0, has[3] - 50.0];
            marks::reshape(&mut doc, id, back, None).unwrap();
            let moved = marks::list(&mut doc, 0)[0].clone();
            assert!(moved.ends.unwrap().iter().zip(back).all(|(a, b)| (a - b).abs() < 0.01), "{turns} {kind:?}");
            assert!((moved.area[0] - mark.area[0] + 100.0).abs() < 0.01 && (moved.area[3] - mark.area[3] + 50.0).abs() < 0.01);
            assert_eq!(moved.rgb, 0x00ff_0000);
            marks::remove(&mut doc, id).unwrap();
        }
    }
}

#[test]
fn remarks_are_answered_and_done() {
    use andromeda_pdf::remarks::{finish, remarks, reply};
    let mut doc = Doc::open(page(0), b"").unwrap();
    let light = marks::add(&mut doc, 0, &New::Words(marks::Kind::Highlight, &[[20.0, 35.0, 70.0, 55.0]]), 0x00ff_d400).unwrap();
    let plain = ink(&doc.save(&Write::default()).unwrap());
    let note = marks::add_by(&mut doc, 0, &New::Note((200.0, 10.0), "यो रकम मिलेन"), 0x00ff_d400, "Asha").unwrap();
    // The first words are the mark's own.
    assert_eq!(reply(&mut doc, light, "Bikash", "Is this right?").unwrap().1, light);
    let (_, first) = reply(&mut doc, light, "आशा राई", "हो").unwrap();
    // An answer to an answer belongs to the same mark.
    reply(&mut doc, first, "Bikash", "Thanks").unwrap();
    finish(&mut doc, light, "Bikash", true).unwrap();
    let doc2 = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
    for doc in [&mut doc, &mut { doc2 }] {
        let all = remarks(doc);
        assert_eq!(all.iter().map(|r| (r.kind, r.done, r.answers.len())).collect::<Vec<_>>(), [(marks::Kind::Note, false, 0), (marks::Kind::Highlight, true, 2)]);
        assert_eq!((all[0].author.as_str(), all[0].text.as_str()), ("Asha", "यो रकम मिलेन"));
        assert_eq!((all[1].author.as_str(), all[1].text.as_str()), ("Bikash", "Is this right?"));
        assert_eq!(all[1].lines.len(), 1);
        assert_eq!((all[1].answers[0].author.as_str(), all[1].answers[0].text.as_str(), all[1].answers[1].text.as_str()), ("आशा राई", "हो", "Thanks"));
        assert!(all[1].answers[0].time.is_some());
        // Neither an answer nor "done" is a mark on the page.
        assert_eq!(marks::list(doc, 0).len(), 2);
    }
    finish(&mut doc, light, "Bikash", false).unwrap();
    assert!(!remarks(&mut doc)[1].done);
    finish(&mut doc, light, "Bikash", true).unwrap();
    finish(&mut doc, light, "Asha", false).unwrap();
    assert!(!remarks(&mut doc)[1].done, "the last word counts");
    // The page shows no icon for them, and they go with their mark.
    marks::remove(&mut doc, note).unwrap();
    assert_eq!(ink(&doc.save(&Write::default()).unwrap()), plain);
    marks::remove(&mut doc, light).unwrap();
    assert!(remarks(&mut doc).is_empty());
    let page = doc.pages()[0].id;
    let annots = doc.get(page).dict().map(|d| doc.at(d, "Annots").array().map_or(0, <[Obj]>::len));
    assert_eq!(annots, Some(0));
    // Nobody speaks in someone else's name: their mark without words gets an answer.
    let theirs = marks::add_by(&mut doc, 0, &New::Words(marks::Kind::Underline, &[[20.0, 35.0, 70.0, 55.0]]), 0x00d9_2d20, "Asha").unwrap();
    assert_ne!(reply(&mut doc, theirs, "Bikash", "Why this?").unwrap().1, theirs);
    let all = remarks(&mut doc);
    assert_eq!((all[0].author.as_str(), all[0].text.as_str(), all[0].answers.len()), ("Asha", "", 1));
}
