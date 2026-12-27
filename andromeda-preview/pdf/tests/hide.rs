//! Words hidden for good: gone from the page, from everything else in the file and from what its boxes give away.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::fonts::Font;
use andromeda_pdf::form;
use andromeda_pdf::hide::{self, Area, Done};
use andromeda_pdf::letters::letters;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::qpdf::{Decode, Write};

/// A page of 400 by 200 with lines 30 apart, the first on 50.
fn lines(text: &[&str]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(400.0, 200.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(14.0);
    for (i, line) in (0u8..).zip(text) {
        cr.move_to(20.0, 50.0 + 30.0 * f64::from(i));
        cr.show_text(line).unwrap();
    }
    drop(cr);
    Doc::open(*surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap(), b"").unwrap()
}

/// Where a page says these words: left, top, right, bottom.
fn place(doc: &Doc, words: &str) -> Area {
    let all = letters(doc, &doc.pages()[0]);
    let (mut text, mut of) = (String::new(), Vec::new());
    for (i, l) in all.all.iter().enumerate() {
        text.push_str(all.says(l));
        of.resize(text.len(), i);
    }
    let at = text.find(words).unwrap_or_else(|| panic!("{words} in {text}"));
    let (first, last) = (&all.all[of[at]], &all.all[of[at + words.len() - 1]]);
    Area { page: 0, rect: [first.x, first.y - 0.8 * first.size, last.x + last.dx, first.y + 0.2 * first.size], words: true }
}

fn hidden(doc: &mut Doc, areas: &[Area]) -> Done {
    hide::hide(doc, areas, &[], &mut |_, _, _| None).unwrap()
}

fn whole(doc: &Doc) -> Vec<u8> {
    doc.save_whole(&Write::default()).unwrap()
}

fn read(bytes: &[u8]) -> String {
    let doc = poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap();
    doc.page(0).unwrap().text().unwrap().to_string()
}

/// All a file holds, opened up.
fn everything(bytes: &[u8]) -> String {
    let doc = Doc::open(bytes.to_vec(), b"").unwrap();
    let mut out = String::new();
    for id in doc.ids() {
        let mut object = Vec::new();
        doc.get(id).write(&mut object);
        object.extend(doc.data(id, Decode::General).unwrap_or_default());
        out.push_str(&String::from_utf8_lossy(&object));
    }
    out
}

/// The page as it looks, a byte for each colour of a pixel.
fn picture(bytes: &[u8]) -> Vec<u8> {
    let doc = poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap();
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, 400, 200).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_source_rgb(1.0, 1.0, 1.0);
    cr.paint().unwrap();
    doc.page(0).unwrap().render(&cr);
    drop(cr);
    surface.data().unwrap().to_vec()
}

#[test]
fn hidden_words_are_nowhere_in_the_file() {
    let mut doc = lines(&["The tenant Asha Rai pays the rent", "The owner is Mohan Thapa"]);
    let title = |doc: &mut Doc, text: &str| {
        let item = doc.add(Dict::new().with("Title", Obj::text(text)));
        let outline = doc.add(Dict::new().with("First", Obj::Ref(item)).with("Last", Obj::Ref(item)));
        doc.change(item, |d| d.set("Parent", Obj::Ref(outline)));
        let root = doc.root_id();
        doc.change(root, |d| d.set("Outlines", Obj::Ref(outline)));
        item
    };
    let item = title(&mut doc, "Asha Rai and आशा राईको घर");
    let page = doc.pages()[0].id;
    let link = Dict::new().with("URI", Obj::Str(b"https://example.com/?q=Asha%20Rai".to_vec())).with("S", "URI");
    let mark = doc.add(Dict::new().with("Subtype", "Link").with("Rect", numbers(&[20.0, 20.0, 60.0, 30.0])).with("A", link));
    doc.change(page, |d| d.set("Annots", vec![Obj::Ref(mark)]));
    doc.commit(vec![0]);

    let area = place(&doc, "Asha Rai");
    let done = hidden(&mut doc, &[area]);
    assert_eq!((done.boxes, done.alike, done.words.as_slice()), (1, 1, ["Asha Rai".to_owned()].as_slice()));
    let bytes = whole(&doc);
    let text = read(&bytes);
    assert!(text.contains("The tenant") && text.contains("pays the rent") && text.contains("Mohan Thapa"), "{text}");
    assert!(!text.contains("Asha"), "{text}");
    let after = Doc::open(bytes.clone(), b"").unwrap();
    assert_eq!(after.text_at(after.get(item).dict().unwrap_or(&Dict::new()), "Title"), None, "the objects have other numbers now");
    let all = everything(&bytes);
    assert!(!all.contains("Asha") && !all.contains("%20Rai"), "{all}");
    assert_eq!(hide::told(&after, &hide::telling(&done.words)), 0);
    let titles: Vec<String> = after.ids().filter_map(|id| after.text_at(after.get(id).dict()?, "Title")).collect();
    assert!(titles.iter().any(|t| t.ends_with("को घर") && !t.contains("आशा")), "{titles:?}");

    // It is one edit, and the document has it all again without it.
    doc.undo();
    assert!(read(doc.current().as_ref()).contains("Asha Rai"));
}

#[test]
fn a_box_does_not_tell_how_long_the_word_was() {
    let looks = |name: &str| {
        let mut doc = lines(&[&format!("Paid to {name} in May"), "And nothing else"]);
        let area = place(&doc, name);
        hidden(&mut doc, &[area]);
        picture(&whole(&doc))
    };
    let (short, long) = (looks("Al"), looks("Alexandria Brown"));
    let off = short.iter().zip(&long).filter(|(a, b)| a.abs_diff(**b) > 40).count();
    assert!(off < 60, "{off} pixels differ");
}

#[test]
fn a_part_of_a_picture_is_black_in_the_picture_itself() {
    let surface = cairo::PdfSurface::for_stream(400.0, 200.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    let image = cairo::ImageSurface::create(cairo::Format::Rgb24, 200, 100).unwrap();
    let on = cairo::Context::new(&image).unwrap();
    on.set_source_rgb(1.0, 0.0, 0.0);
    on.paint().unwrap();
    drop(on);
    cr.scale(2.0, 2.0);
    cr.set_source_surface(&image, 0.0, 0.0).unwrap();
    cr.paint().unwrap();
    drop(cr);
    let mut doc = Doc::open(*surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap(), b"").unwrap();
    let done = hidden(&mut doc, &[Area { page: 0, rect: [100.0, 50.0, 200.0, 100.0], words: false }]);
    assert_eq!((done.boxes, done.pictures, done.dropped), (1, 1, 0));
    let bytes = whole(&doc);
    let after = Doc::open(bytes, b"").unwrap();
    let id = after.ids().find(|id| after.get(*id).dict().is_some_and(|d| d.is("Subtype", "Image"))).unwrap();
    let data = after.data(id, Decode::General).unwrap();
    assert_eq!(data.len(), 200 * 100 * 3);
    let red = |x: usize, y: usize| data[(y * 200 + x) * 3];
    assert!(red(60, 30) < 40 && red(95, 45) < 40, "the hidden part is still in the picture");
    assert!(red(20, 20) > 200 && red(150, 80) > 200, "the rest went too");
}

#[test]
fn what_a_field_says_goes_too() {
    let mut doc = lines(&["Name"]);
    let page = doc.pages()[0].id;
    let field = Dict::new().with("Subtype", "Widget").with("FT", "Tx").with("T", Obj::text("name")).with("P", Obj::Ref(page));
    let field = doc.add(field.with("Rect", numbers(&[100.0, 145.0, 300.0, 165.0])).with("DA", Obj::text("/Helv 12 Tf 0 g")));
    doc.change(page, |d| d.set("Annots", vec![Obj::Ref(field)]));
    let root = doc.root_id();
    doc.change(root, |d| d.set("AcroForm", Dict::new().with("Fields", vec![Obj::Ref(field)]).with("DA", Obj::text("/Helv 12 Tf 0 g"))));
    doc.commit(vec![0]);
    form::fill(&mut doc, field.0, "Dear Asha Rai").unwrap();
    let area = place(&doc, "Asha Rai");
    hidden(&mut doc, &[area]);
    let bytes = whole(&doc);
    assert!(!everything(&bytes).contains("Asha"));
    let value = form::fields(&Doc::open(bytes, b"").unwrap())[0].value.clone();
    assert!(value.starts_with("Dear ") && !value.contains("Asha"), "{value}");
}

#[test]
fn fonts_do_not_keep_the_letters_of_what_went() {
    let mut doc = lines(&["Dear Asha Rai", "nothing"]);
    let fonts = |doc: &Doc| -> Vec<Font> {
        let all = doc.reachable().into_iter().map(|id| doc.get(id));
        all.filter_map(|o| Some(Font::read(doc, o.dict().filter(|d| d.is("Type", "Font") && d.has("ToUnicode"))?))).collect()
    };
    assert!(fonts(&doc).iter().any(|f| f.has('R') && f.has('D')));
    let area = place(&doc, "Asha Rai");
    assert_eq!(hidden(&mut doc, &[area]).fonts, 0);
    let bytes = whole(&doc);
    assert!(read(&bytes).starts_with("Dear"));
    let after = fonts(&Doc::open(bytes, b"").unwrap());
    assert!(after.iter().any(|f| f.has('D') && f.has('g')));
    assert!(!after.iter().any(|f| ['A', 's', 'R'].iter().any(|c| f.has(*c))));
}
