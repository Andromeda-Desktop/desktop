//! Changes to the text and pictures that a page came with, on pages of our own: what another reader sees after them.

use std::sync::{Mutex, MutexGuard, PoisonError};

use andromeda_pdf::Page;
use andromeda_pdf::doc::Doc;
use andromeda_pdf::edit::change::{Done, Piece, Refused, change, pieces, remove};
use andromeda_pdf::edit::layout::{Align, Kind, Layout, read};
use andromeda_pdf::edit::pictures;
use andromeda_pdf::edit::trace::trace;
use andromeda_pdf::marks::Picture;
use andromeda_pdf::object::{Dict, numbers};
use andromeda_pdf::qpdf::Write;

const LONG: &str = "The library opens at nine and closes at six on every day of the week but one, and the reading room upstairs \
    stays open until ten for those who asked for a seat before noon, which many of them forget to do in the first weeks.";

/// Cairo closes the font files it has no place for even where another thread just began to use one, and looking for
/// a face opens many. The Viewer has one thread for this; here each test waits for the one before.
static ONE: Mutex<()> = Mutex::new(());
thread_local!(static TURN: MutexGuard<'static, ()> = ONE.lock().unwrap_or_else(PoisonError::into_inner));

/// A page of 400 x 500 points with what `draw` puts there.
fn page(draw: impl Fn(&cairo::Context)) -> Doc {
    TURN.with(|_| ());
    let surface = cairo::PdfSurface::for_stream(400.0, 500.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    draw(&cr);
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

fn text(cr: &cairo::Context, (x, y): (f64, f64), wide: f64, words: &str, justify: bool) {
    let layout = pangocairo::functions::create_layout(cr);
    layout.set_font_description(Some(&pango::FontDescription::from_string("Liberation Serif, Noto Serif Devanagari 11")));
    layout.set_width((wide * f64::from(pango::SCALE)) as i32);
    layout.set_justify(justify);
    layout.set_text(words);
    cr.move_to(x, y);
    pangocairo::functions::show_layout(cr, &layout);
}

fn first(doc: &Doc) -> (Page, Layout) {
    let page = doc.pages()[0];
    (page, read(doc, &page))
}

fn at(layout: &Layout, words: &str) -> usize {
    layout.blocks.iter().position(|b| pieces(layout, b).iter().any(|p| p.text.contains(words))).unwrap_or_else(|| panic!("{words} is not in {:?}", layout.blocks.iter().map(|b| pieces(layout, b)).collect::<Vec<_>>()))
}

/// Gives the block with `old` in it `new` there.
fn put(doc: &mut Doc, old: &str, new: &str) -> Result<Done, Refused> {
    let (_, layout) = first(doc);
    let i = at(&layout, old);
    let mut all = pieces(&layout, &layout.blocks[i]);
    let piece = all.iter_mut().find(|p| p.text.contains(old)).unwrap();
    piece.text = piece.text.replacen(old, new, 1);
    let done = change(doc, &layout, i, &all);
    if done.is_ok() {
        assert!(doc.commit(vec![0]) || old == new);
    } else {
        doc.rollback();
    }
    done
}

/// What poppler reads, one space between words.
fn reads(doc: &Doc) -> String {
    let bytes = doc.save(&Write::default()).unwrap();
    let file = poppler::Document::from_bytes(&glib::Bytes::from(&bytes), None).unwrap();
    let text = file.page(0).unwrap().text().unwrap().to_string();
    text.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// The page at a pixel to the point, in grey.
fn looks(doc: &Doc) -> Vec<u8> {
    let bytes = doc.save(&Write::default()).unwrap();
    let file = poppler::Document::from_bytes(&glib::Bytes::from(&bytes), None).unwrap();
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, 400, 500).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_source_rgb(1.0, 1.0, 1.0);
    cr.paint().unwrap();
    file.page(0).unwrap().render(&cr);
    drop(cr);
    let data = surface.data().unwrap();
    data.chunks_exact(4).map(|p| ((u32::from(p[0]) + u32::from(p[1]) + u32::from(p[2])) / 3) as u8).collect()
}

/// How many pixels between two heights differ.
fn differs(a: &[u8], b: &[u8], from: usize, to: usize) -> usize {
    a[from * 400..to * 400].iter().zip(&b[from * 400..to * 400]).filter(|(a, b)| a.abs_diff(**b) > 24).count()
}

#[test]
fn a_paragraph_is_set_again_and_the_rest_makes_room() {
    let mut doc = page(|cr| {
        text(cr, (50.0, 40.0), 300.0, "A line above", false);
        text(cr, (50.0, 80.0), 300.0, LONG, true);
        text(cr, (50.0, 180.0), 300.0, "The line under it stays its own.", false);
    });
    let (_, layout) = first(&doc);
    let block = &layout.blocks[at(&layout, "library")];
    assert_eq!((block.kind, block.align, block.lines.len()), (Kind::Paragraph, Align::Both, 5));
    let before = looks(&doc);
    let done = put(&mut doc, "a seat before noon", "a warm seat by the window at the front desk before noon on the same day").unwrap();
    let after = looks(&doc);
    // The first three lines are the same dots; the last ones are not.
    assert_eq!(differs(&before, &after, 0, 116), 0);
    assert!(differs(&before, &after, 116, 180) > 100);
    let read = reads(&doc);
    assert!(read.contains("a warm seat by the window at the front desk before noon on the same day, which many"), "{read}");
    assert!(read.contains("The line under it stays its own."));
    assert!(!done.stand_in);
    let (_, layout) = first(&doc);
    let new = &layout.blocks[at(&layout, "library")];
    assert_eq!((new.align, new.lines.len()), (Align::Both, 6));
    // Undo leaves the bytes that were there.
    doc.undo();
    assert_eq!(looks(&doc), before);
}

#[test]
fn the_same_text_changes_nothing() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, LONG, true));
    let before = looks(&doc);
    put(&mut doc, "library", "library").unwrap();
    assert_eq!(looks(&doc), before);
}

#[test]
fn a_changed_paragraph_can_be_changed_again() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, LONG, true));
    let words = |doc: &Doc| -> Vec<(String, f64, f64)> {
        let (_, layout) = first(doc);
        layout.blocks[0].lines.iter().flat_map(|l| l.words.iter().map(|w| (w.text(), w.x0(), l.y))).collect()
    };
    let before = words(&doc);
    put(&mut doc, "nine", "half past nine").unwrap();
    assert_eq!(reads(&doc), LONG.replace("nine", "half past nine"));
    put(&mut doc, "half past nine", "nine").unwrap();
    assert_eq!(reads(&doc), LONG);
    // Every word is back where it was, but for how the spaces of a line are shared.
    for (a, b) in before.iter().zip(&words(&doc)) {
        assert!(a.0 == b.0 && (a.1 - b.1).abs() < 1.0 && (a.2 - b.2).abs() < 0.05, "{a:?} {b:?}");
    }
}

#[test]
fn letters_the_file_lacks_come_from_this_computer() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "Open every day", false));
    let done = put(&mut doc, "every", "Quick jazz").unwrap();
    assert!(done.stand_in);
    assert_eq!(reads(&doc), "Open Quick jazz day");
}

#[test]
fn nepali_and_hindi_are_typed_as_syllables() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "पुस्तकालय बिहान नौ बजे खुल्छ र साँझ छ बजे बन्द हुन्छ।", false));
    put(&mut doc, "नौ बजे", "साढे नौ बजे क्षेत्रीय").unwrap();
    let read = reads(&doc);
    assert!(read.contains("साढे नौ बजे") && read.contains("क्षेत्रीय"), "{read}");
    put(&mut doc, "साँझ", "शाम को विद्यार्थी").unwrap();
    assert!(reads(&doc).contains("विद्यार्थी"));
}

#[test]
fn a_table_row_grows_with_its_text() {
    let row = |cr: &cairo::Context, y: f64, a: &str, b: &str| {
        text(cr, (54.0, y + 4.0), 90.0, a, false);
        text(cr, (154.0, y + 4.0), 190.0, b, false);
    };
    let mut doc = page(|cr| {
        for y in [40.0, 64.0, 88.0, 112.0] {
            cr.move_to(50.0, y);
            cr.line_to(350.0, y);
        }
        for x in [50.0, 150.0, 350.0] {
            cr.move_to(x, 40.0);
            cr.line_to(x, 112.0);
        }
        cr.set_line_width(0.7);
        cr.stroke().unwrap();
        row(cr, 40.0, "Name", "What it is");
        row(cr, 64.0, "Paper", "White, for the printer");
        row(cr, 88.0, "Pens", "Blue and black");
    });
    let (_, layout) = first(&doc);
    assert_eq!(layout.blocks[at(&layout, "Paper")].kind, Kind::Cell);
    let foot = |doc: &Doc| {
        let (_, layout) = first(doc);
        let b = &layout.blocks[at(&layout, "Pens")];
        (b.area()[1], b.cell.unwrap())
    };
    let (y, cell) = foot(&doc);
    put(&mut doc, "for the printer", "for the large printer in the room at the end of the hall").unwrap();
    let (y2, cell2) = foot(&doc);
    let by = y - y2;
    assert!(by > 8.0 && by < 20.0, "{by}");
    assert!((cell[1] - cell2[1] - by).abs() < 0.1 && (cell[3] - cell2[3] - by).abs() < 0.1, "{cell:?} {cell2:?}");
}

#[test]
fn without_room_the_page_stays_as_it_was() {
    let mut doc = page(|cr| {
        for i in 0..32 {
            text(cr, (50.0, 14.0 + 15.0 * f64::from(i)), 300.0, &format!("Line {i} of a page that is full from its top to its foot"), false);
        }
    });
    let before = looks(&doc);
    let more = format!("full {LONG}");
    assert_eq!(put(&mut doc, "full", &more).unwrap_err(), Refused::Room);
    assert_eq!(looks(&doc), before);
}

#[test]
fn a_block_goes_with_all_its_letters() {
    let mut doc = page(|cr| {
        text(cr, (50.0, 80.0), 300.0, LONG, true);
        text(cr, (50.0, 200.0), 300.0, "What stays", false);
    });
    let (_, layout) = first(&doc);
    remove(&mut doc, &layout, at(&layout, "library")).unwrap();
    doc.commit(vec![0]);
    assert_eq!(reads(&doc), "What stays");
}

/// A page with a grey picture of 100 x 60 points at 50, 300, inside a clip of its own size.
fn with_picture() -> Doc {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "Words", false));
    let image = Dict::new().with("Subtype", "Image").with("Width", 1).with("Height", 1).with("BitsPerComponent", 8).with("ColorSpace", "DeviceGray");
    let image = doc.add_stream(image, vec![100]);
    let draw = doc.add_stream(Dict::new(), b"q 50 300 100 60 re W n q 100 0 0 60 50 300 cm /Im Do Q Q".to_vec());
    let page = doc.pages()[0].id;
    doc.change(page, |d| {
        d.set("Contents", draw);
        d.set("Resources", Dict::new().with("XObject", Dict::new().with("Im", image)));
        d.set("MediaBox", numbers(&[0.0, 0.0, 400.0, 500.0]));
    });
    doc.commit(vec![0]);
    doc
}

/// The box of the pixels that are this dark, from the top.
fn dark(doc: &Doc, level: u8) -> [usize; 4] {
    let mut out = [usize::MAX, usize::MAX, 0, 0];
    for (i, _) in looks(doc).iter().enumerate().filter(|(_, p)| p.abs_diff(level) < 6) {
        let (x, y) = (i % 400, i / 400);
        out = [out[0].min(x), out[1].min(y), out[2].max(x + 1), out[3].max(y + 1)];
    }
    out
}

#[test]
fn pictures_move_and_grow_out_of_their_clip() {
    let mut doc = with_picture();
    assert_eq!(dark(&doc, 100), [50, 140, 150, 200]);
    let page = doc.pages()[0];
    let t = trace(&doc, &page);
    let all = pictures::pictures(&t);
    assert_eq!((all.len(), all[0].area, all[0].ground), (1, [50.0, 300.0, 150.0, 360.0], false));
    pictures::place(&mut doc, &t, &all[0], [200.0, 100.0, 350.0, 190.0]).unwrap();
    doc.commit(vec![0]);
    assert_eq!(dark(&doc, 100), [200, 310, 350, 400]);
    let t = trace(&doc, &page);
    pictures::remove(&mut doc, &t, &pictures::pictures(&t)[0]).unwrap();
    doc.commit(vec![0]);
    assert!(looks(&doc).iter().all(|p| *p == 255));
}

#[test]
fn another_picture_keeps_its_own_shape() {
    let mut doc = with_picture();
    let page = doc.pages()[0];
    let t = trace(&doc, &page);
    let square = Picture { width: 2, height: 2, rgb: vec![40; 12], alpha: vec![255; 4] };
    let area = pictures::replace(&mut doc, &t, &pictures::pictures(&t)[0], &square).unwrap();
    doc.commit(vec![0]);
    assert_eq!(area.map(f64::round), [70.0, 300.0, 130.0, 360.0]);
    assert_eq!(dark(&doc, 40), [70, 140, 130, 200]);
}

#[test]
fn a_new_picture_stands_upright_on_a_turned_page() {
    let mut doc = with_picture();
    let id = doc.pages()[0].id;
    doc.change(id, |p| p.set("Rotate", 90));
    doc.commit(vec![0]);
    let page = doc.pages()[0];
    let t = trace(&doc, &page);
    // The left pixel is dark, the right one is nearly white.
    let wide = Picture { width: 2, height: 1, rgb: vec![40, 40, 40, 250, 250, 250], alpha: vec![255; 2] };
    pictures::add(&mut doc, &t, page.rect_to_page([200.0, 200.0, 300.0, 300.0]), &wide).unwrap();
    doc.commit(vec![0]);
    assert_eq!(pictures::pictures(&trace(&doc, &page)).len(), 2);
    assert_eq!(dark(&doc, 40), [200, 225, 250, 275]);
}

#[test]
fn centered_lines_grow_to_both_sides_and_end_where_they_did() {
    let mut doc = page(|cr| {
        text(cr, (50.0, 80.0), 300.0, LONG, false);
        for (y, line) in [(200.0, "Mabel Rivers"), (213.0, "mabel@rivers.example"), (226.0, "12 Mill Lane")] {
            let layout = pangocairo::functions::create_layout(cr);
            layout.set_font_description(Some(&pango::FontDescription::from_string("Liberation Serif 11")));
            layout.set_text(line);
            cr.move_to(200.0 - f64::from(layout.pixel_size().0) / 2.0, y);
            pangocairo::functions::show_layout(cr, &layout);
        }
    });
    put(&mut doc, "mabel@rivers", "mabel.and.everyone.at.the.mill@rivers").unwrap();
    doc.commit(vec![0]);
    let (_, layout) = first(&doc);
    let block = &layout.blocks[at(&layout, "everyone")];
    assert_eq!(block.lines.iter().map(|l| l.text()).collect::<Vec<_>>(), ["Mabel Rivers", "mabel.and.everyone.at.the.mill@rivers.example", "12 Mill Lane"]);
    assert!(block.lines.iter().all(|l| (f64::midpoint(l.x0, l.x1) - 200.0).abs() < 1.5));
}

#[test]
fn the_line_under_a_part_of_a_word_goes_with_it() {
    let mut doc = page(|cr| {
        text(cr, (50.0, 80.0), 300.0, "Rivers run down,[10] and lakes stay where they are.", false);
        let layout = pangocairo::functions::create_layout(cr);
        layout.set_font_description(Some(&pango::FontDescription::from_string("Liberation Serif 11")));
        layout.set_text("Rivers run down,[10] and lakes stay where they are.");
        let x = |i: i32| 50.0 + f64::from(layout.index_to_pos(i).x()) / f64::from(pango::SCALE);
        cr.rectangle(x(16), 95.0, x(20) - x(16), 0.7);
        cr.fill().unwrap();
    });
    let line = |doc: &Doc| trace(doc, &doc.pages()[0]).shapes.iter().map(|s| s.area).find(|a| a[3] - a[1] < 1.0).unwrap();
    let was = line(&doc);
    put(&mut doc, "run", "often run").unwrap();
    doc.commit(vec![0]);
    let now = line(&doc);
    let (_, layout) = first(&doc);
    let word = layout.blocks[0].lines[0].words.iter().find(|w| w.text() == "down,[10]").unwrap();
    assert!((now[0] - word.letters[5].x0).abs() < 0.5 && (now[2] - word.letters[8].x1).abs() < 0.5, "{was:?} {now:?}");
    assert!(now[0] > was[0] + 10.0);
}

#[test]
fn short_lines_end_where_a_person_ended_them() {
    let mut doc = page(|cr| {
        cr.set_line_width(0.5);
        for x in [20.0, 200.0] {
            cr.rectangle(x, 80.0, 180.0, 40.0);
            cr.stroke().unwrap();
            text(cr, (x + 5.0, 85.0), 170.0, "Harbor 15\nSeptember 29", false);
        }
    });
    put(&mut doc, "15", "5").unwrap();
    doc.commit(vec![0]);
    let (_, layout) = first(&doc);
    let lines: Vec<String> = layout.blocks.iter().flat_map(|b| &b.lines).map(|l| l.text()).collect();
    assert_eq!(lines, ["Harbor 5", "September 29", "Harbor 15", "September 29"]);
}

#[test]
fn a_picture_over_words_hides_them() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "Under it", false));
    let page = doc.pages()[0];
    let area = page.rect_to_page([0.0, 0.0, 300.0, 300.0]);
    let covered = |doc: &Doc| {
        let (_, layout) = first(doc);
        let all = pictures::pictures(&layout.trace);
        pictures::covers(&layout, all.last().unwrap(), &layout.blocks[0])
    };
    let t = trace(&doc, &page);
    let glass = Picture { width: 1, height: 1, rgb: vec![40; 3], alpha: vec![90] };
    pictures::add(&mut doc, &t, area, &glass).unwrap();
    doc.commit(vec![0]);
    assert!(!covered(&doc));
    let t = trace(&doc, &page);
    pictures::add(&mut doc, &t, area, &Picture { alpha: vec![255], ..glass }).unwrap();
    doc.commit(vec![0]);
    assert!(covered(&doc));
}

#[test]
fn another_alignment_sets_every_line_again() {
    let mut doc = page(|cr| {
        text(cr, (50.0, 80.0), 300.0, LONG, false);
        text(cr, (50.0, 180.0), 300.0, "The line under it stays its own.", false);
    });
    let (_, mut layout) = first(&doc);
    let i = at(&layout, "library");
    let all = pieces(&layout, &layout.blocks[i]);
    let before = layout.blocks[i].lines.len();
    (layout.blocks[i].align, layout.blocks[i].again) = (Align::Right, true);
    change(&mut doc, &layout, i, &all).unwrap();
    doc.commit(vec![0]);
    let (_, layout) = first(&doc);
    let new = &layout.blocks[at(&layout, "library")];
    assert_eq!((new.align, new.lines.len()), (Align::Right, before));
    assert!(reads(&doc).starts_with(LONG));
}

#[test]
fn larger_letters_push_the_lines_under_them_down() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, LONG, false));
    let (_, layout) = first(&doc);
    let i = at(&layout, "library");
    let was: Vec<f64> = layout.blocks[i].lines.iter().map(|l| l.y).collect();
    let mut all = pieces(&layout, &layout.blocks[i]);
    for p in &mut all {
        p.look.size *= 1.5;
    }
    change(&mut doc, &layout, i, &all).unwrap();
    doc.commit(vec![0]);
    let (_, layout) = first(&doc);
    let now: Vec<f64> = layout.blocks[0].lines.iter().map(|l| l.y).collect();
    assert!(now.len() > was.len());
    assert!(((now[0] - now[1]) - 1.5 * (was[0] - was[1])).abs() < 0.1, "{was:?} {now:?}");
    assert_eq!(reads(&doc), LONG);
}

#[test]
fn a_caret_has_a_place_at_every_letter_and_space() {
    for new in ["The end of it all.\n\nAnd a new line ", "\nThe end of it all.", "", "The  end   of it all.\n"] {
        let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "The end of it all.", false));
        let (_, layout) = first(&doc);
        let mut all = pieces(&layout, &layout.blocks[0]);
        all.truncate(1);
        all[0].text = new.into();
        let done = change(&mut doc, &layout, 0, &all).unwrap();
        let places: Vec<usize> = done.carets.iter().map(|c| c.0).collect();
        assert_eq!(places, (0..=new.chars().count()).collect::<Vec<_>>(), "{new:?}");
        let y = |at: usize| done.carets[at].1[1];
        match new.find('\n') {
            Some(0) => assert!(y(0) > y(1) + 5.0, "{:?}", done.carets),
            Some(at) => assert!(y(at) > y(at + 1) + 5.0 && (y(0) - y(at)).abs() < 0.01, "{:?}", done.carets),
            None => {}
        }
    }
}

#[test]
fn a_new_line_in_a_list_is_its_next_item() {
    let list = |signs: [&'static str; 3]| {
        page(move |cr| {
            text(cr, (50.0, 20.0), 300.0, "What to bring on the first day", false);
            for (i, (sign, said)) in signs.iter().zip(["A letter from the bank", "Two photographs", "The receipt"]).enumerate() {
                let y = 50.0 + 18.0 * i as f64;
                text(cr, (60.0, y), 30.0, sign, false);
                text(cr, (80.0, y), 270.0, said, false);
            }
            text(cr, (50.0, 120.0), 300.0, "Come early.", false);
        })
    };
    let signs = |doc: &Doc| -> Vec<String> { first(doc).1.blocks.iter().filter(|b| b.kind == Kind::Item).map(|b| format!("{} {}", b.sign, b.text())).collect() };
    let mut doc = list(["1.", "2.", "3."]);
    put(&mut doc, "Two photographs", "Two photographs\nA pen\nPaper").unwrap();
    assert_eq!(signs(&doc), ["1. A letter from the bank", "2. Two photographs", "3. A pen", "4. Paper", "5. The receipt"]);
    let (_, layout) = first(&doc);
    let y: Vec<f64> = layout.blocks.iter().filter(|b| b.kind == Kind::Item).map(|b| b.lines[0].y).collect();
    assert!(y.windows(2).all(|w| (w[0] - w[1] - 18.0).abs() < 0.1), "{y:?}");
    let mut doc = list(["•", "•", "•"]);
    put(&mut doc, "photographs", "photographs\nA pen").unwrap();
    assert_eq!(signs(&doc), ["• A letter from the bank", "• Two photographs", "• A pen", "• The receipt"]);
    // The bullet is there before the first letter, and what is below has gone down.
    let mut doc = list(["•", "•", "•"]);
    let (_, layout) = first(&doc);
    let low = layout.blocks[at(&layout, "Come")].lines[0].y;
    put(&mut doc, "photographs", "photographs\n").unwrap();
    let (_, layout) = first(&doc);
    assert_eq!(layout.trace.glyphs.iter().filter(|g| layout.trace.fonts[g.font].font.says(g.code).is_some_and(|s| s == "•")).count(), 4);
    assert!((low - layout.blocks[at(&layout, "Come")].lines[0].y - 18.0).abs() < 0.1);
    // A line of the same item gets no sign.
    put(&mut doc, "The receipt", "The receipt\u{2028}and a copy").unwrap();
    assert_eq!(signs(&doc).len(), 3);
}

#[test]
fn letters_lean_where_their_font_has_no_italic() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "नेपाल सुन्दर छ र सबैलाई स्वागत छ", false));
    let leans = |doc: &Doc| first(doc).1.trace.glyphs.iter().filter(|g| g.lean() > 0.1).count();
    let mut turn = |on: bool| {
        let (_, layout) = first(&doc);
        let all: Vec<_> = pieces(&layout, &layout.blocks[0]).into_iter().map(|mut p| { p.look.italic = on; p }).collect();
        change(&mut doc, &layout, 0, &all).unwrap();
        doc.commit(vec![0]);
        let (_, layout) = first(&doc);
        assert!(pieces(&layout, &layout.blocks[0]).iter().all(|p| p.look.italic == on));
        leans(&doc)
    };
    assert!(turn(true) > 10);
    assert_eq!(turn(false), 0);
}

#[test]
fn a_line_under_words_comes_and_goes() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "Read this before the meeting", false));
    let under = |doc: &mut Doc, words: &[&str]| {
        let (_, layout) = first(doc);
        let was = pieces(&layout, &layout.blocks[0]);
        let said: String = was.iter().map(|p| p.text.as_str()).collect();
        let all: Vec<_> = said.split_inclusive(' ').map(|w| Piece { text: w.into(), look: was[0].look.clone(), under: words.contains(&w.trim()) }).collect();
        change(doc, &layout, 0, &all).unwrap();
        doc.commit(vec![0]);
        let (_, layout) = first(doc);
        let lined: Vec<String> = pieces(&layout, &layout.blocks[0]).iter().filter(|p| p.under).map(|p| p.text.trim().to_owned()).collect();
        let long: f64 = layout.trace.shapes.iter().flat_map(|s| &s.parts).map(|p| p[2] - p[0]).sum();
        (lined, long)
    };
    let (lined, one) = under(&mut doc, &["before", "the"]);
    assert_eq!(lined, ["before the"]);
    let (lined, more) = under(&mut doc, &["this", "before", "the"]);
    assert_eq!(lined, ["this before the"]);
    assert!(more > one + 15.0);
    let (lined, _) = under(&mut doc, &["this", "the"]);
    assert_eq!(lined, ["this", "the"]);
    let (lined, none) = under(&mut doc, &[]);
    assert!(lined.is_empty() && none < 0.1, "{none}");
}

#[test]
fn words_that_run_the_other_way_keep_their_order() {
    let mixed = "The word for library is مكتبة عامة كبيرة in Arabic and the street is شارع الحرية on every map of the town that I have seen so far.";
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, mixed, false));
    put(&mut doc, "word", "nicest word").unwrap();
    assert_eq!(first(&doc).1.blocks[0].text(), mixed.replace("word", "nicest word"));
    let gaps = |doc: &Doc| {
        let (_, layout) = first(doc);
        layout.blocks[0].lines.iter().flat_map(|l| {
            let mut at: Vec<(f64, f64)> = l.words.iter().map(|w| (w.x0(), w.x1())).collect();
            at.sort_by(|a, b| a.0.total_cmp(&b.0));
            at.windows(2).map(|w| w[1].0 - w[0].1).collect::<Vec<_>>()
        }).fold(0.0, f64::max)
    };
    assert!(gaps(&doc) < 6.0, "{}", gaps(&doc));
    let back = "سيعقد الاجتماع في فندق Grand Hotel Plaza يوم الأحد مع فريق Andromeda Desktop الجديد الساعة 10 صباحا بحضور الجميع في المدينة.";
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, back, false));
    put(&mut doc, "Hotel", "Old Hotel").unwrap();
    assert_eq!(first(&doc).1.blocks[0].text(), back.replace("Hotel", "Old Hotel"));
    assert!(gaps(&doc) < 6.0, "{}", gaps(&doc));
}

#[test]
fn a_word_from_two_fonts_stands_together() {
    let mut doc = page(|cr| text(cr, (50.0, 80.0), 300.0, "Come early to the hall", false));
    // No font has all of these.
    put(&mut doc, "early", "early\u{2611}xyz").unwrap();
    let (_, layout) = first(&doc);
    let word = &layout.blocks[0].lines[0].words[1];
    assert_eq!((word.text().as_str(), layout.blocks[0].lines[0].words.len()), ("early\u{2611}xyz", 5));
}

/// Pieces of text at places, 11 points high.
fn lines(cr: &cairo::Context, family: &str, all: &[(f64, f64, &str)]) {
    for (x, y, line) in all {
        let layout = pangocairo::functions::create_layout(cr);
        layout.set_font_description(Some(&pango::FontDescription::from_string(&format!("{family} 11"))));
        layout.set_text(line);
        cr.move_to(*x, *y);
        pangocairo::functions::show_layout(cr, &layout);
    }
}

fn texts(doc: &Doc) -> Vec<String> {
    let (_, layout) = first(doc);
    layout.blocks.iter().flat_map(|b| &b.lines).map(andromeda_pdf::edit::layout::Line::text).collect()
}

#[test]
fn letters_of_this_computer_look_like_those_around_them() {
    for (family, bold, size) in [("Liberation Serif Bold", true, 1.0), ("Liberation Serif", false, 1.0), ("Liberation Sans", false, 1.0)] {
        let mut doc = page(|cr| lines(cr, family, &[(50.0, 80.0, "Mill rain stirs all this hill land")]));
        // A name that tells nothing.
        let ids: Vec<_> = trace(&doc, &doc.pages()[0]).fonts.iter().filter_map(|f| f.resource.id()).collect();
        for id in ids {
            doc.change(id, |d| d.set("BaseFont", "Unheard"));
        }
        doc.commit(vec![0]);
        put(&mut doc, "all", "you").unwrap();
        doc.commit(vec![0]);
        let all = trace(&doc, &doc.pages()[0]);
        let new = all.glyphs.iter().find(|g| all.fonts[g.font].font.says(g.code) == Some("y")).unwrap();
        let face = &all.fonts[new.font].font.face;
        let serif = family.contains("Serif");
        assert_eq!((face.bold, face.kind() == andromeda_pdf::encoding::Kind::Serif), (bold, serif), "{face:?}");
        assert!((new.size() / 11.0 / (96.0 / 72.0) - size).abs() < 0.12, "{}", new.size());
    }
}

#[test]
fn words_stay_out_of_the_fields_of_a_form() {
    let mut doc = page(|cr| lines(cr, "Liberation Sans", &[(40.0, 80.0, "Family name"), (40.0, 100.0, "Street")]));
    let page = doc.pages()[0].id;
    let field = |doc: &mut Doc, y: f64| doc.add(Dict::new().with("Type", "Annot").with("Subtype", "Widget").with("F", 4).with("Rect", numbers(&[130.0, y, 300.0, y + 14.0])));
    let fields = [field(&mut doc, 403.0), field(&mut doc, 383.0)];
    doc.change(page, |d| d.set("Annots", fields.map(andromeda_pdf::object::Obj::from).to_vec()));
    doc.commit(vec![0]);
    put(&mut doc, "Family name", "Family name of the child").unwrap();
    doc.commit(vec![0]);
    assert_eq!(texts(&doc), ["Family name", "of the child", "Street"]);
    let top = |id| doc.numbers_at(doc.get(id).dict().unwrap(), "Rect")[3];
    // The first one stands beside, the second goes down with its own words.
    assert!((top(fields[0]) - 417.0).abs() < 0.01 && top(fields[1]) < 390.0, "{} {}", top(fields[0]), top(fields[1]));
}

#[test]
fn dots_before_a_page_number_give_way() {
    let dots = ".".repeat(40);
    let mut doc = page(|cr| lines(cr, "Liberation Serif", &[(50.0, 80.0, &format!("The mill {dots} 12")), (50.0, 100.0, &format!("The river {dots} 31"))]));
    let (_, layout) = first(&doc);
    let end = layout.blocks[at(&layout, "12")].lines[0].x1;
    put(&mut doc, "The mill", "The mill by the river").unwrap();
    doc.commit(vec![0]);
    let (_, layout) = first(&doc);
    let block = &layout.blocks[at(&layout, "12")];
    assert_eq!(block.lines.len(), 1);
    assert!((block.lines[0].x1 - end).abs() < 0.5);
    assert!(block.lines[0].text().matches('.').count() < 40);
}

#[test]
fn lines_that_begin_anew_stay_apart() {
    for (all, old, new) in [
        (["Room 1 - not taken yet", "Room 2 - taken"], "Room 2", "Room and garden 2"),
        (["Mill on the river bank", "Phone: 01 445 667"], "river", "wide and slow river"),
        (["Harbor of the old town", "44600 Kathmandu"], "old", "very old and quiet"),
    ] {
        let mut doc = page(|cr| lines(cr, "Liberation Sans", &[(50.0, 80.0, all[0]), (50.0, 93.0, all[1])]));
        put(&mut doc, old, new).unwrap();
        doc.commit(vec![0]);
        let want: Vec<String> = all.iter().map(|l| l.replacen(old, new, 1)).collect();
        assert_eq!(texts(&doc), want);
    }
}

#[test]
fn a_line_at_the_right_margin_keeps_its_end() {
    let mut doc = page(|cr| {
        lines(cr, "Liberation Sans", &[(330.0, 40.0, "Page 7")]);
        text(cr, (50.0, 80.0), 314.0, LONG, true);
    });
    let edge = |doc: &Doc| {
        let (_, layout) = first(doc);
        let block = &layout.blocks[at(&layout, " 7")];
        (block.align, block.lines.len(), block.lines[0].x1)
    };
    let was = edge(&doc);
    assert_eq!(was.0, Align::Right);
    put(&mut doc, "Page 7", "This is page 7").unwrap();
    doc.commit(vec![0]);
    let now = edge(&doc);
    assert!(now.1 == 1 && (now.2 - was.2).abs() < 0.5);
}

#[test]
fn a_colour_behind_each_line_hides_no_words() {
    let all = ["Rivers run down to the sea and", "lakes stay where they are for", "as long as it rains now and then"];
    let mut doc = page(|cr| {
        for (i, line) in (0u8..).zip(all) {
            let y = 80.0 + 15.0 * f64::from(i);
            let layout = pangocairo::functions::create_layout(cr);
            layout.set_font_description(Some(&pango::FontDescription::from_string("Liberation Serif 11")));
            layout.set_text(line);
            cr.set_source_rgb(1.0, 0.9, 0.5);
            cr.rectangle(50.0, y, f64::from(layout.pixel_size().0) + 1.0, 15.0);
            cr.fill().unwrap();
            cr.set_source_rgb(0.0, 0.0, 0.0);
            cr.move_to(50.0, y);
            pangocairo::functions::show_layout(cr, &layout);
        }
    });
    let (_, layout) = first(&doc);
    assert_eq!(layout.blocks.len(), 1);
    put(&mut doc, "down", "down and down and down").unwrap();
    assert!(reads(&doc).contains("down and down and down to the sea and lakes stay"));
}

/// The boxes of the marks of a page, by kind.
fn marks(doc: &Doc) -> Vec<(String, Vec<f64>)> {
    let page = doc.get(doc.pages()[0].id);
    let list = doc.at(page.dict().unwrap(), "Annots");
    let kind = |d: &Dict| String::from_utf8_lossy(d.get("Subtype").and_then(andromeda_pdf::object::Obj::name).unwrap_or_default()).into_owned();
    let one = |v: &andromeda_pdf::object::Obj| doc.resolve(v).dict().map(|d| (kind(d), doc.numbers_at(d, "QuadPoints")));
    list.array().unwrap_or_default().iter().filter_map(one).collect()
}

#[test]
fn marks_follow_what_is_typed_over_them() {
    // Marks that stand in the page's own list, as some programs write them.
    let marked = || {
        let mut doc = page(|cr| lines(cr, "Liberation Sans", &[(50.0, 80.0, "Rivers run down to lakes")]));
        let (page, layout) = first(&doc);
        let words = &layout.blocks[0].lines[0].words;
        let over = |a: f64, z: f64| numbers(&[a, 419.0, z, 419.0, a, 403.0, z, 403.0]);
        let (down, lakes) = (&words[2], &words[4]);
        let mark = |kind: &str, a: f64, z: f64| Dict::new().with("Type", "Annot").with("Subtype", kind).with("Rect", numbers(&[a, 403.0, z, 419.0])).with("QuadPoints", over(a, z));
        let list = [mark("Highlight", down.x0(), down.x1()), mark("Underline", lakes.letters[0].x0, lakes.letters[2].x1)];
        doc.change(page.id, |d| d.set("Annots", list.map(andromeda_pdf::object::Obj::from).to_vec()));
        doc.commit(vec![0]);
        doc
    };
    let word = |doc: &Doc, word: &str| {
        let (_, layout) = first(doc);
        let found = layout.blocks[0].lines[0].words.iter().find(|w| w.text() == word).unwrap().clone();
        (found.x0(), found.x1(), found.letters[2].x1)
    };
    let near = |quads: &[f64], a: f64, z: f64| (quads[0] - a).abs() < 0.6 && (quads[2] - z).abs() < 0.6;
    // Moved, with the part of a word too.
    let mut doc = marked();
    put(&mut doc, "Rivers", "The rivers").unwrap();
    doc.commit(vec![0]);
    let (now, down, lakes) = (marks(&doc), word(&doc, "down"), word(&doc, "lakes"));
    assert!(near(&now[0].1, down.0, down.1) && near(&now[1].1, lakes.0, lakes.2), "{now:?} {down:?} {lakes:?}");
    // Typed over.
    let mut doc = marked();
    put(&mut doc, "down", "away").unwrap();
    doc.commit(vec![0]);
    let (now, away) = (marks(&doc), word(&doc, "away"));
    assert!(near(&now[0].1, away.0, away.1), "{now:?} {away:?}");
    // Taken out.
    let mut doc = marked();
    put(&mut doc, " down", "").unwrap();
    doc.commit(vec![0]);
    assert_eq!(marks(&doc).into_iter().map(|m| m.0).collect::<Vec<_>>(), ["Underline"]);
}

#[test]
fn a_phrase_is_typed_in_one_font() {
    let mut doc = page(|cr| lines(cr, "Liberation Serif", &[(50.0, 80.0, "Mill rain stirs all this hill land")]));
    let ids: Vec<_> = trace(&doc, &doc.pages()[0]).fonts.iter().filter_map(|f| f.resource.id()).collect();
    for id in ids {
        doc.change(id, |d| d.set("BaseFont", "Unheard"));
    }
    doc.commit(vec![0]);
    // The file has the letters of "that" and "hill", and lacks some of the others.
    put(&mut doc, "all", "all that every hill you").unwrap();
    doc.commit(vec![0]);
    let all = trace(&doc, &doc.pages()[0]);
    let (_, layout) = first(&doc);
    let words = &layout.blocks[0].lines[0].words;
    let font = |w: &str| all.glyphs[words.iter().find(|x| x.text() == w).unwrap().letters[0].glyphs[0]].font;
    assert!(["every", "you"].iter().all(|w| font(w) == font("that")) && font("rain") != font("that"));
}

#[test]
fn rows_without_a_line_between_them_stay_apart() {
    // By their upright lines.
    let mut doc = page(|cr| {
        cr.set_line_width(0.4);
        for (i, names) in [["Mill road", "Old bridge"], ["Hill top", "New bridge"]].iter().enumerate() {
            let y = if i == 0 { 80.0 } else { 96.0 };
            for x in [40.0, 130.0, 220.0] {
                cr.move_to(x, y);
                cr.line_to(x, y + 16.0);
                cr.stroke().unwrap();
            }
            lines(cr, "Liberation Sans", &[(46.0, y, names[0]), (136.0, y, names[1])]);
        }
    });
    put(&mut doc, "Mill road", "Mill").unwrap();
    doc.commit(vec![0]);
    assert!(texts(&doc).contains(&"Mill".to_owned()) && texts(&doc).contains(&"Hill top".to_owned()));
    // By what stands beside them.
    let mut doc = page(|cr| lines(cr, "Liberation Sans", &[(50.0, 80.0, "Amount due"), (160.0, 80.0, "273.13"), (50.0, 95.0, "Date"), (160.0, 95.0, "Jun 3, 2013")]));
    let (_, layout) = first(&doc);
    assert_ne!(at(&layout, "Amount"), at(&layout, "Date"));
    put(&mut doc, "Amount due", "Amount still due").unwrap();
}

#[test]
fn another_script_takes_the_font_the_page_has_for_it() {
    let mut doc = page(|cr| {
        lines(cr, "Liberation Serif", &[(50.0, 80.0, "Office of the mayor")]);
        lines(cr, "Noto Sans Devanagari", &[(50.0, 110.0, "\u{928}\u{92a}\u{93e}\u{932} \u{915}\u{93e} \u{928}\u{926}\u{940}")]);
    });
    put(&mut doc, "Office", "\u{928}\u{92a} Office").unwrap();
    doc.commit(vec![0]);
    let all = trace(&doc, &doc.pages()[0]);
    let (_, layout) = first(&doc);
    let new = &layout.blocks[at(&layout, "Office")].lines[0].words[0].letters[0];
    let own = &layout.blocks[at(&layout, "\u{928}\u{926}\u{940}")].lines[0].words[0].letters[0];
    assert_eq!(all.fonts[all.glyphs[new.glyphs[0]].font].font.face.family, all.fonts[all.glyphs[own.glyphs[0]].font].font.face.family);
}

#[test]
fn a_space_under_a_letter_parts_no_word() {
    // Where a text from right to left ends, its last space can stand under the last letter.
    let doc = page(|cr| lines(cr, "Liberation Sans", &[(50.0, 80.0, "Mill"), (50.5, 80.0, " "), (75.0, 80.0, "road")]));
    let all = trace(&doc, &doc.pages()[0]);
    assert!(all.glyphs.iter().filter(|g| (g.m[4] - 50.5).abs() < 0.1).count() == 1);
    assert_eq!(texts(&doc), ["Mill road"]);
}

#[test]
fn a_line_under_the_end_of_a_word_stays_when_the_word_is_taken_apart() {
    let mut doc = page(|cr| {
        lines(cr, "Liberation Sans", &[(50.0, 80.0, "Rivers downhill")]);
        cr.set_line_width(0.6);
        cr.move_to(136.0, 94.0);
        cr.line_to(152.0, 94.0);
        cr.stroke().unwrap();
    });
    let under = |doc: &Doc| {
        let all = trace(doc, &doc.pages()[0]);
        let line = all.shapes.iter().map(|s| s.area).find(|a| a[3] - a[1] < 1.0 && a[2] - a[0] > 5.0).unwrap_or_default();
        let (_, layout) = first(doc);
        let over = |l: &andromeda_pdf::edit::layout::Letter| line[2].min(l.x1) - line[0].max(l.x0) > 0.5 * (l.x1 - l.x0);
        layout.blocks[0].lines[0].words.iter().flat_map(|w| &w.letters).filter(|l| over(l)).map(|l| l.text.clone()).collect::<String>()
    };
    let was = under(&doc);
    assert!(was.len() > 2 && "downhill".ends_with(&was), "{was}");
    put(&mut doc, "downhill", "slowly down hill").unwrap();
    doc.commit(vec![0]);
    assert_eq!(under(&doc), was);
}

#[test]
fn nepali_typed_for_a_font_that_is_not_there_keeps_its_letters() {
    // The Latin font in its place draws a slash as a slash; there it is the key of a letter.
    for (typed, shown) in [("g]kfn ;/sf/ lzIff ljefu", "नेपाल सरकार शिक्षा विभाग"), ("lzIff ;/sf/ ljefu sf7df8f}+", "शिक्षा सरकार विभाग काठमाडौं")] {
        let doc = page(|cr| lines(cr, "Liberation Sans", &[(20.0, 50.0, typed)]));
        assert_eq!(texts(&doc), [shown]);
    }
}
