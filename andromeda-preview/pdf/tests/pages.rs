//! Pages moved, turned, taken out and put in: what another reader sees, and that what is gone is gone.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::form;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::pages;
use andromeda_pdf::qpdf::Write;
use andromeda_pdf::stamp;

/// Pages that say their names, with a bookmark each, a box of a form each and a link from the first to the last.
fn book(names: &[&str]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(300.0, 200.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    for name in names {
        cr.move_to(20.0, 50.0);
        cr.show_text(name).unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let mut doc = Doc::open(bytes, b"").unwrap();
    let all = doc.pages();
    let place = |page| Obj::Array(vec![Obj::Ref(page), Obj::Name(b"Fit".to_vec())]);
    let outline = doc.add(Dict::new().with("Type", "Outlines"));
    let items: Vec<_> = names.iter().map(|name| doc.add(Dict::new().with("Title", Obj::text(&format!("To {name}"))).with("Parent", Obj::Ref(outline)))).collect();
    let mut fields = Vec::new();
    for (i, page) in all.iter().enumerate() {
        doc.change(items[i], |d| {
            d.set("Dest", place(page.id));
            if i > 0 {
                d.set("Prev", Obj::Ref(items[i - 1]));
            }
            if let Some(&next) = items.get(i + 1) {
                d.set("Next", Obj::Ref(next));
            }
        });
        let field = doc.add(
            Dict::new()
                .with("Subtype", "Widget")
                .with("FT", "Tx")
                .with("T", Obj::text(&format!("box {i}")))
                .with("P", Obj::Ref(page.id))
                .with("Rect", numbers(&[20.0, 20.0, 200.0, 40.0])),
        );
        fields.push(Obj::Ref(field));
        let mut marks = vec![Obj::Ref(field)];
        if i == 0 {
            // By a name, as Word writes them.
            let link = Dict::new().with("Subtype", "Link").with("Rect", numbers(&[20.0, 140.0, 80.0, 160.0])).with("Dest", Obj::text("the end"));
            marks.push(Obj::Ref(doc.add(link)));
        }
        doc.change(page.id, |d| d.set("Annots", marks));
    }
    doc.change(outline, |d| {
        d.set("First", Obj::Ref(items[0]));
        d.set("Last", Obj::Ref(items[items.len() - 1]));
        d.set("Count", i64::try_from(items.len()).unwrap());
    });
    let root = doc.root_id();
    let names = Dict::new().with("Names", vec![Obj::text("the end"), place(all[all.len() - 1].id)]);
    doc.change(root, |d| {
        d.set("Outlines", Obj::Ref(outline));
        d.set("AcroForm", Dict::new().with("Fields", fields).with("DA", Obj::text("/Helv 12 Tf 0 g")));
        d.set("Names", Dict::new().with("Dests", names));
    });
    doc.commit(vec![]);
    Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap()
}

fn read(bytes: &[u8]) -> poppler::Document {
    poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap()
}

fn words(doc: &poppler::Document) -> Vec<String> {
    (0..doc.n_pages()).map(|i| doc.page(i).unwrap().text().unwrap().trim().to_owned()).collect()
}

fn saved(doc: &Doc) -> Vec<u8> {
    doc.save(&Write::default()).unwrap()
}

/// Without the number of the file at its end, which is made from the time.
fn unnumbered(mut bytes: Vec<u8>) -> Vec<u8> {
    let end = bytes.windows(4).rposition(|w| w == b"/ID ").unwrap_or(bytes.len());
    bytes.truncate(end);
    bytes
}

/// The titles of the bookmarks, by the document's own objects.
fn titles(doc: &Doc) -> Vec<String> {
    let mut out = Vec::new();
    let mut next = doc.dict_at(&doc.root(), "Outlines").get("First").cloned();
    while let Some(item) = next {
        let dict = doc.resolve(&item).dict().cloned().unwrap();
        out.push(doc.text_at(&dict, "Title").unwrap());
        next = dict.get("Next").cloned();
    }
    out
}

#[test]
fn pages_change_places_and_come_back() {
    let mut doc = book(&["one", "two", "three", "four"]);
    let before = unnumbered(saved(&doc));
    assert!(pages::arrange(&mut doc, &[3, 0, 1, 2]));
    assert_eq!(words(&read(doc.current().as_ref())), ["four", "one", "two", "three"]);
    assert_eq!(words(&read(&saved(&doc))), ["four", "one", "two", "three"]);
    assert_eq!(titles(&doc).len(), 4);
    assert_eq!(doc.undo(), Some(vec![0, 1, 2, 3]));
    assert!(unnumbered(saved(&doc)) == before, "undo is not exact");
    assert!(!pages::arrange(&mut doc, &[]));
    assert!(!pages::arrange(&mut doc, &[4]));
    assert_eq!(doc.edits(), 0);
}

#[test]
fn a_page_taken_out_leaves_nothing_behind() {
    let mut doc = book(&["one", "secret", "three"]);
    let box_there = form::fields(&doc)[1].id;
    form::fill(&mut doc, box_there, "hidden words").unwrap();
    assert!(pages::arrange(&mut doc, &[0, 2]));
    let bytes = saved(&doc);
    assert_eq!(words(&read(&bytes)), ["one", "three"]);
    let after = Doc::open(bytes, b"").unwrap();
    assert_eq!(titles(&after), ["To one", "To three"]);
    assert_eq!(form::fields(&after).len(), 2);
    for id in after.ids() {
        let mut text = Vec::new();
        after.get(id).write(&mut text);
        text.extend(after.data(id, andromeda_pdf::qpdf::Decode::General).unwrap_or_default());
        let text = String::from_utf8_lossy(&text);
        assert!(!text.contains("secret") && !text.contains("hidden words"), "{id:?}: {text}");
    }
    doc.undo();
    assert_eq!(words(&read(&saved(&doc))), ["one", "secret", "three"]);
}

#[test]
fn a_page_twice_is_two_pages() {
    let mut doc = book(&["one", "two"]);
    assert!(pages::arrange(&mut doc, &[0, 0, 1]));
    assert!(pages::turn(&mut doc, &[1], 1));
    let after = read(&saved(&doc));
    assert_eq!(words(&after), ["one", "one", "two"]);
    assert_eq!([0, 1, 2].map(|i| after.page(i).unwrap().size().0), [300.0, 200.0, 300.0]);
    assert_eq!(form::fields(&doc).len(), 2);
}

#[test]
fn pages_of_another_file_bring_their_boxes_and_links() {
    let mut doc = book(&["one", "two"]);
    let other = book(&["red", "green", "blue"]);
    assert!(pages::insert(&mut doc, &other, &[0, 2], 1));
    let bytes = saved(&doc);
    assert_eq!(words(&read(&bytes)), ["one", "red", "blue", "two"]);
    let mut after = Doc::open(bytes, b"").unwrap();
    // "box 0" was here already.
    let mut names: Vec<String> = form::fields(&after).iter().map(|f| format!("{} {}", f.page, after.text_at(after.get((f.id, 0)).dict().unwrap(), "T").unwrap())).collect();
    names.sort();
    assert_eq!(names, ["0 box 0", "1 box 0 2", "2 box 2", "3 box 1"]);
    let link = read(after.current().as_ref()).page(1).unwrap();
    assert_eq!(link.link_mapping().len(), 1);
    // Each answers for itself.
    let second = form::fields(&after).iter().find(|f| f.page == 1).unwrap().id;
    form::fill(&mut after, second, "क्षेत्र").unwrap();
    assert_eq!(form::fields(&after).iter().filter(|f| !f.value.is_empty()).count(), 1);
    // Nothing of the page that stayed behind.
    assert!(doc.pages().len() == 4 && doc.undo().is_some() && doc.pages().len() == 2);
}

#[test]
fn a_part_is_a_file_of_its_own() {
    let mut doc = book(&["one", "two", "three"]);
    let part = pages::own_file(&doc, &[2, 0]).unwrap();
    assert_eq!(words(&read(&part)), ["three", "one"]);
    assert_eq!(doc.pages().len(), 3);
    assert!(pages::blank(&mut doc, 3));
    assert_eq!(words(&read(&saved(&doc))), ["one", "two", "three", ""]);
}

/// As Word writes them: one list of fonts for all pages, and tags that say the words again.
#[test]
fn a_part_leaves_what_it_does_not_use() {
    let mut doc = book(&["one", "two"]);
    let pages = doc.pages();
    let big = doc.add_stream(Dict::new(), (0..40_000u32).flat_map(|i| i.wrapping_mul(2_654_435_761).to_le_bytes()).collect());
    let tree = doc.add(Dict::new());
    let mut parts = Vec::new();
    for (i, page) in pages.iter().enumerate() {
        let part = Dict::new().with("S", "Figure").with("P", Obj::Ref(tree)).with("Pg", Obj::Ref(page.id)).with("K", 0);
        parts.push(Obj::Ref(doc.add(part.with("Alt", Obj::text(["a hill", "a secret lake"][i])))));
        let mut dict = doc.get(page.id).dict().cloned().unwrap();
        let mut resources = doc.dict_at(&dict, "Resources");
        resources.set("Pattern", Dict::new().with("Unused", Obj::Ref(big)));
        dict.set("Resources", resources);
        dict.set("StructParents", i64::try_from(i).unwrap());
        doc.set(page.id, dict);
    }
    let numbers = parts.iter().enumerate().flat_map(|(i, p)| [Obj::Int(i64::try_from(i).unwrap()), Obj::Array(vec![p.clone()])]).collect::<Vec<_>>();
    doc.set(tree, Dict::new().with("Type", "StructTreeRoot").with("K", parts).with("ParentTree", Dict::new().with("Nums", numbers)));
    let root = doc.root_id();
    doc.change(root, |d| d.set("StructTreeRoot", Obj::Ref(tree)));
    doc.commit(vec![]);
    let bytes = pages::own_file(&doc, &[0]).unwrap();
    assert!(bytes.len() < 40_000, "{}", bytes.len());
    assert_eq!(words(&read(&bytes)), ["one"]);
    let part = Doc::open(bytes, b"").unwrap();
    let said: Vec<String> = part.ids().filter_map(|id| part.text_at(part.get(id).dict()?, "Alt")).collect();
    assert_eq!(said, ["a hill"]);
    assert!(pages::arrange(&mut doc, &[0]));
    let left = Doc::open(saved(&doc), b"").unwrap();
    assert_eq!(left.ids().filter_map(|id| left.text_at(left.get(id).dict()?, "Alt")).collect::<Vec<_>>(), ["a hill"]);
}

#[test]
fn a_cut_page_is_smaller_and_whole_again() {
    let mut doc = book(&["one"]);
    pages::turn(&mut doc, &[0], 1);
    assert!(pages::crop(&mut doc, &[0], [0.0, 0.0, 0.5, 1.0]));
    assert_eq!(read(&saved(&doc)).page(0).unwrap().size(), (100.0, 300.0));
    assert!(pages::uncrop(&mut doc, &[0]));
    assert_eq!(read(&saved(&doc)).page(0).unwrap().size(), (200.0, 300.0));
}

#[test]
fn many_pages_are_found_in_a_tree() {
    let names: Vec<String> = (0..300).map(|i| format!("p{i}")).collect();
    let names: Vec<&str> = names.iter().map(String::as_str).collect();
    let mut doc = book(&names);
    let order: Vec<usize> = (0..300).rev().collect();
    assert!(pages::arrange(&mut doc, &order));
    let after = words(&read(&saved(&doc)));
    assert_eq!((after[0].as_str(), after[299].as_str(), after.len()), ("p299", "p0", 300));
}

#[test]
fn numbers_follow_their_pages() {
    let line = |place: u8, text: &str| stamp::Line { place, kind: 0, how: 1, text: text.into() };
    let how = stamp::Numbers { lines: vec![line(4, "{n} / {all}")], zero: '0', size: 10.0, first: 1, least: 1, sheets: false };
    let mut doc = book(&["one", "two", "three"]);
    pages::turn(&mut doc, &[2], 1);
    let plain = words(&read(&saved(&doc)));
    // Not on the cover.
    assert!(stamp::number(&mut doc, &[1, 2], Some(&how)));
    assert_eq!(stamp::numbers_on(&doc), Some(how.clone()));
    let on = |doc: &Doc| words(&read(&saved(doc))).iter().map(|w| w.split_whitespace().collect::<String>()).collect::<Vec<_>>();
    assert_eq!(on(&doc), ["one", "two1/2", "three2/2"]);
    pages::arrange(&mut doc, &[2, 0, 1]);
    assert_eq!(on(&doc), ["three1/2", "one", "two2/2"]);
    pages::arrange(&mut doc, &[1, 2]);
    assert_eq!(on(&doc), ["one", "two1/1"]);
    doc.undo();
    let nepali = stamp::Numbers { lines: vec![line(4, "पृष्ठ {n}")], zero: '०', first: 12, ..how };
    assert!(stamp::number(&mut doc, &[0, 1, 2], Some(&nepali)));
    assert!(on(&doc)[2].contains("१४"), "{:?}", on(&doc));
    assert!(stamp::number(&mut doc, &[], None));
    pages::arrange(&mut doc, &[1, 2, 0]);
    assert_eq!(words(&read(&saved(&doc))), plain);
    assert_eq!(stamp::numbers_on(&doc), None);
}

#[test]
fn words_stand_at_the_edges_beside_the_numbers() {
    let line = |place: u8, kind: u8, text: &str| stamp::Line { place, kind, how: 0, text: text.into() };
    let how = stamp::Numbers {
        lines: vec![line(0, 1, "Yearly report"), line(2, 2, "११ पुस २०८३"), line(5, 0, "AB-{n}")],
        zero: '0',
        size: 8.0,
        first: 41,
        least: 6,
        sheets: true,
    };
    let mut doc = book(&["one", "two", "three"]);
    assert!(stamp::number(&mut doc, &[0, 1, 2], Some(&how)));
    assert_eq!(stamp::numbers_on(&doc), Some(how.clone()));
    // Where a word starts and ends, and how far from the top, of a page of 300 by 200.
    let at = |doc: &Doc, page: i32, word: &str| {
        let r = read(&saved(doc)).page(page).unwrap().find_text(word).first().cloned().unwrap_or_else(|| panic!("no {word} on {page}"));
        [r.x1(), r.x2(), 200.0 - r.y2()]
    };
    let near = |a: f64, b: f64| assert!((a - b).abs() < 2.0, "{a} is not {b}");
    let (front, back) = (at(&doc, 0, "Yearly report"), at(&doc, 1, "Yearly report"));
    near(front[0], 28.0);
    near(back[1], 272.0);
    assert!(front[2] < 40.0, "{front:?}");
    let number = at(&doc, 0, "AB-000041");
    near(number[1], 272.0);
    assert!(number[2] > 160.0, "{number:?}");
    near(at(&doc, 1, "AB-000042")[0], 28.0);
    near(at(&doc, 2, "AB-000043")[1], 272.0);
    // A page that moved to the back of a sheet has its words on the other side.
    pages::arrange(&mut doc, &[1, 0, 2]);
    near(at(&doc, 0, "AB-000041")[1], 272.0);
    near(at(&doc, 1, "AB-000042")[0], 28.0);

    // Long ones get smaller, and stay apart and on the page.
    let long = "The long name of a file that says all that is in it, and then says some more of it";
    let how = stamp::Numbers { lines: vec![line(0, 1, long), line(1, 0, "{n} / {all}"), line(2, 3, "Asha Rai")], sheets: false, least: 1, ..how };
    assert!(stamp::number(&mut doc, &[0], Some(&how)));
    let (name, right) = (at(&doc, 0, long), at(&doc, 0, "Asha Rai"));
    near(name[0], 28.0);
    assert!(name[1] < 130.0, "{name:?}");
    near(right[1], 272.0);
    assert!(stamp::number(&mut doc, &[0], Some(&stamp::Numbers { lines: vec![line(0, 1, long), line(2, 3, "Asha Rai")], ..how })));
    let (name, right) = (at(&doc, 0, long), at(&doc, 0, "Asha Rai"));
    assert!(name[1] > 200.0 && name[1] < right[0] - 8.0, "{name:?} {right:?}");
}

#[test]
fn a_watermark_changes_and_goes() {
    let mut doc = book(&["one", "two"]);
    let how = stamp::Watermark { text: "Draft".into(), rgb: 0xd0_30_30, strong: 0.2, slanted: true };
    assert!(stamp::watermark(&mut doc, &[0, 1], Some(&how)));
    assert!(stamp::watermark(&mut doc, &[0], Some(&stamp::Watermark { text: "मस्यौदा".into(), slanted: false, ..how })));
    assert_eq!(stamp::watermark_on(&doc).unwrap().text, "मस्यौदा");
    assert_eq!(words(&read(&saved(&doc)))[1], "two");
    assert!(stamp::watermark(&mut doc, &[], None));
    assert_eq!(words(&read(&saved(&doc))), ["one", "two"]);
}

/// A JPEG with a red left half and a blue right half, and the Exif that says how the camera was held.
fn photo(width: u16, height: u16, up: u8) -> Vec<u8> {
    let rgb: Vec<u8> = (0..height).flat_map(|_| (0..width).flat_map(|x| if x < width / 2 { [220, 20, 20] } else { [20, 20, 220] })).collect();
    let mut plain = andromeda_pdf::copy::jpeg(width.into(), height.into(), rgb, 95).unwrap();
    let mut exif = b"\xff\xe1\x00\x22Exif\0\0II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0".to_vec();
    exif.extend_from_slice(&[up, 0, 0, 0, 0, 0, 0, 0]);
    exif[3] = u8::try_from(exif.len() - 2).unwrap();
    plain.splice(2..2, exif);
    plain
}

#[test]
fn a_photo_is_a_page_the_way_it_was_held() {
    use andromeda_pdf::photo::{Photo, page};
    let look = |doc: &Doc, index: i32| {
        let bytes = glib::Bytes::from_owned(doc.current().as_ref().to_vec());
        let page = poppler::Document::from_bytes(&bytes, None).unwrap().page(index).unwrap();
        let (w, h) = page.size();
        #[allow(clippy::cast_possible_truncation)]
        let mut surface = cairo::ImageSurface::create(cairo::Format::Rgb24, w as i32, h as i32).unwrap();
        page.render(&cairo::Context::new(&surface).unwrap());
        let stride = usize::try_from(surface.stride()).unwrap();
        let data = surface.data().unwrap().to_vec();
        let red = move |x: f64, y: f64| {
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let at = (y * h) as usize * stride + (x * w) as usize * 4;
            data[at + 2] > 150 && data[at] < 100
        };
        ((w, h), [red(0.3, 0.5), red(0.7, 0.5), red(0.5, 0.3), red(0.5, 0.7)])
    };
    let mut doc = book(&["one"]);
    // Pages of 300 x 200: a photo lying down fits as they do, one that stands gets its page upright.
    assert!(page(&mut doc, 1, &Photo::Jpeg(&photo(90, 60, 1))));
    assert_eq!(look(&doc, 1), ((300.0, 200.0), [true, false, look(&doc, 1).1[2], look(&doc, 1).1[3]]));
    assert!(page(&mut doc, 1, &Photo::Jpeg(&photo(90, 60, 6))), "turned right to stand");
    assert_eq!(look(&doc, 1).0, (200.0, 300.0));
    assert_eq!(look(&doc, 1).1[2..], [true, false], "its left side is on top");
    assert!(page(&mut doc, 1, &Photo::Jpeg(&photo(90, 60, 8))));
    assert_eq!(look(&doc, 1).1[2..], [false, true], "its left side is at the bottom");
    assert!(page(&mut doc, 1, &Photo::Jpeg(&photo(90, 60, 3))));
    assert_eq!(look(&doc, 1).1[..2], [false, true], "upside down");
    let saved = doc.save(&Write::default()).unwrap();
    assert!(!saved.windows(4).any(|w| w == b"Exif"), "what the camera told stays out");
    let clear = andromeda_pdf::marks::Picture { width: 2, height: 1, rgb: vec![255, 0, 0, 0, 0, 255], alpha: vec![255, 0] };
    assert!(page(&mut doc, 0, &Photo::Plain(&clear)));
    assert!(!page(&mut doc, 0, &Photo::Jpeg(b"\xff\xd8\xffnothing")) && !page(&mut doc, 99, &Photo::Plain(&clear)));
    assert_eq!(doc.pages().len(), 6);
}
