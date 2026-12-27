//! Pages as Word and Excel files, opened again and read.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::office::page::{Area, Why};
use andromeda_pdf::office::{self, Painted, Painter, Read, docx, xlsx};
use std::io::Read as _;

const WIDE: f64 = 595.0;
const HIGH: f64 = 842.0;

struct Nothing;

impl Painter for Nothing {
    fn open(&mut self, _: Vec<u8>) -> bool {
        false
    }

    fn paint(&mut self, _: usize, _: Area, _: f64) -> Option<Painted> {
        None
    }
}

/// Pages, each drawn by a function.
fn pages(draw: &[&dyn Fn(&cairo::Context)]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(WIDE, HIGH, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for page in draw {
        page(&cr);
        cr.show_page().unwrap();
    }
    drop(cr);
    Doc::open(*surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap(), b"").unwrap()
}

fn say(cr: &cairo::Context, x: f64, y: f64, size: f64, text: &str) {
    cr.set_source_rgb(0.0, 0.0, 0.0);
    cr.select_font_face("Liberation Sans", cairo::FontSlant::Normal, cairo::FontWeight::Normal);
    cr.set_font_size(size);
    cr.move_to(x, y);
    cr.show_text(text).unwrap();
}

/// Text that ends at `x`, as figures do.
fn ends(cr: &cairo::Context, x: f64, y: f64, text: &str) {
    cr.select_font_face("Liberation Sans", cairo::FontSlant::Normal, cairo::FontWeight::Normal);
    cr.set_font_size(10.0);
    let wide = cr.text_extents(text).unwrap().x_advance();
    say(cr, x - wide, y, 10.0, text);
}

fn read(doc: &Doc) -> Read {
    let all: Vec<usize> = (0..doc.pages().len()).collect();
    office::read(doc, &all, &mut |_| true).unwrap().unwrap()
}

/// A file of a zip archive.
fn part(zip: &[u8], name: &str) -> String {
    let number = |at: usize, n: usize| zip[at..at + n].iter().rev().fold(0, |v, b| v << 8 | usize::from(*b));
    let mut at = 0;
    while zip[at..].starts_with(b"PK\x03\x04") {
        let (packed, long, called, extra) = (number(at + 8, 2), number(at + 18, 4), number(at + 26, 2), number(at + 28, 2));
        let from = at + 30 + called + extra;
        if &zip[at + 30..at + 30 + called] == name.as_bytes() {
            let body = &zip[from..from + long];
            let mut out = String::new();
            if packed == 8 {
                flate2::read::DeflateDecoder::new(body).read_to_string(&mut out).unwrap();
            } else {
                out.push_str(std::str::from_utf8(body).unwrap());
            }
            return out;
        }
        at = from + long;
    }
    panic!("no {name}")
}

/// What stands between two marks, each time.
fn between<'a>(text: &'a str, from: &'a str, to: &'a str) -> Vec<&'a str> {
    text.split(from).skip(1).filter_map(|s| s.split_once(to)).map(|s| s.0).collect()
}

/// The words of each paragraph of a Word file.
fn paragraphs(file: &[u8]) -> Vec<String> {
    let body = part(file, "word/document.xml");
    between(&body, "<w:p>", "</w:p>").iter().map(|p| between(p, "<w:t", "</w:t>").iter().filter_map(|t| t.split_once('>')).map(|t| t.1).collect::<String>()).filter(|p| !p.is_empty()).collect()
}

fn word(doc: &Doc) -> Vec<u8> {
    docx::write(doc, &read(doc), &mut Nothing, &mut |_| true).unwrap().unwrap()
}

#[test]
fn lines_become_paragraphs_and_a_heading() {
    let doc = pages(&[&|cr| {
        say(cr, 72.0, 90.0, 22.0, "Water for the valley");
        for (i, line) in (0u8..).zip([
            "The new pipe brings water from the hills to nine wards of the town, and",
            "the work on it began in the spring after two dry years in which wells that",
            "had never failed before gave nothing at all for many weeks.",
        ]) {
            say(cr, 72.0, 130.0 + 14.0 * f64::from(i), 11.0, line);
        }
        for (i, line) in (0u8..).zip([
            "Each house pays for what it uses, and the first bills were sent in June to",
            "those who had asked for a meter.",
        ]) {
            say(cr, 72.0, 186.0 + 14.0 * f64::from(i), 11.0, line);
        }
    }]);
    let file = word(&doc);
    let all = paragraphs(&file);
    assert_eq!(all.len(), 3, "{all:?}");
    assert_eq!(all[0], "Water for the valley");
    assert!(all[1].contains("town, and the work") && all[1].ends_with("many weeks."), "{all:?}");
    assert!(all[2].starts_with("Each house") && all[2].ends_with("a meter."), "{all:?}");
    let body = part(&file, "word/document.xml");
    assert!(body.contains("<w:pStyle w:val=\"Heading1\"/>"), "{body}");
    assert!(!body.contains("wps:txbx"), "words are in the text, not in boxes on the page");
}

const SHOPS: [(&str, &str, &str); 8] = [
    ("Bhaktapur", "1,204.50", "12"),
    ("Biratnagar", "980.00", "7"),
    ("Birgunj", "(310.25)", "3"),
    ("Dharan", "2,41,300.00", "41"),
    ("Hetauda", "77.10", "1"),
    ("Itahari", "5,000.00", "9"),
    ("Janakpur", "640.75", "18"),
    ("Pokhara", "12,850.40", "102"),
];

fn shops(cr: &cairo::Context, rows: &[(&str, &str, &str)]) {
    say(cr, 72.0, 100.0, 10.0, "Shop");
    ends(cr, 360.0, 100.0, "Amount");
    ends(cr, 480.0, 100.0, "Bills");
    for (i, (shop, amount, bills)) in (0u8..).zip(rows) {
        let y = 118.0 + 16.0 * f64::from(i);
        say(cr, 72.0, y, 10.0, shop);
        ends(cr, 360.0, y, amount);
        ends(cr, 480.0, y, bills);
    }
}

#[test]
fn a_table_without_lines_over_two_pages_is_one_sheet_of_numbers() {
    let doc = pages(&[&|cr| shops(cr, &SHOPS[..5]), &|cr| shops(cr, &SHOPS[5..])]);
    let made = xlsx::write(&read(&doc)).unwrap();
    assert_eq!(made.sheets, 1);
    let sheet = part(&made.bytes, "xl/worksheets/sheet1.xml");
    let mut numbers: Vec<f64> = between(&sheet, "<v>", "</v>").iter().filter_map(|v| v.parse().ok()).collect();
    numbers.retain(|n| n.fract() != 0.0 || *n > 100.0 || *n < 0.0);
    assert_eq!(numbers, [1204.5, 980.0, -310.25, 241_300.0, 77.1, 5000.0, 640.75, 12850.4, 102.0], "{sheet}");
    let words = part(&made.bytes, "xl/sharedStrings.xml");
    for (shop, ..) in SHOPS {
        assert!(words.contains(shop), "{shop} in {words}");
    }
    assert_eq!(words.matches("Amount").count(), 1, "its head stands once: {words}");
}

#[test]
fn a_page_without_a_table_makes_no_excel_file() {
    let doc = pages(&[&|cr| say(cr, 72.0, 100.0, 11.0, "A letter with nothing to count in it.")]);
    assert!(xlsx::write(&read(&doc)).is_none());
}

#[test]
fn pages_that_are_only_pictures_are_told() {
    let scan = |cr: &cairo::Context| {
        let picture = cairo::ImageSurface::create(cairo::Format::Rgb24, 595, 842).unwrap();
        let on = cairo::Context::new(&picture).unwrap();
        on.set_source_rgb(0.9, 0.9, 0.8);
        on.paint().unwrap();
        drop(on);
        cr.set_source_surface(&picture, 0.0, 0.0).unwrap();
        cr.paint().unwrap();
    };
    let doc = pages(&[&|cr| say(cr, 72.0, 100.0, 11.0, "The papers follow."), &scan, &scan]);
    let places = read(&doc).places();
    assert_eq!(places.iter().map(|p| (p.why, p.page, p.last)).collect::<Vec<_>>(), [(Why::Scan, 1, 2)]);
}

#[test]
fn it_stops_when_told_to() {
    let doc = pages(&[&|cr| say(cr, 72.0, 100.0, 11.0, "One"), &|cr| say(cr, 72.0, 100.0, 11.0, "Two")]);
    assert!(office::read(&doc, &[0, 1], &mut |far| far < 0.2).unwrap().is_none());
}
