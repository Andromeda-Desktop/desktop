//! Compare: two versions of a document made here, and what the helper says of them.

use andromeda_preview_helper::compare::{Comparing, Opening};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::sync::{Mutex, MutexGuard};

type Area = [f32; 4];

/// One test at a time. Poppler makes its colour profile at the first page that a process reads, with no lock, and two
/// threads there at once can crash. The helper itself has poppler on one thread.
fn alone() -> MutexGuard<'static, ()> {
    static ALONE: Mutex<()> = Mutex::new(());
    ALONE.lock().unwrap_or_else(|failed| failed.into_inner())
}

#[derive(Debug)]
struct Change {
    moved: bool,
    was: String,
    is: String,
    old: Vec<(u32, Area)>,
    new: Vec<(u32, Area)>,
}

struct Told {
    changes: Vec<Change>,
    pairs: Vec<(u32, u32)>,
    looks: Vec<(u32, [Area; 2])>,
}

struct Reader(Vec<u8>, usize);

impl Reader {
    fn new(fd: Option<rustix::fd::OwnedFd>) -> Self {
        let mut bytes = Vec::new();
        if let Some(fd) = fd {
            let mut file = File::from(fd);
            file.seek(SeekFrom::Start(0)).unwrap();
            file.read_to_end(&mut bytes).unwrap();
        }
        Self(bytes, 0)
    }

    fn word(&mut self) -> u32 {
        self.1 += 4;
        u32::from_le_bytes(self.0[self.1 - 4..self.1].try_into().unwrap())
    }

    fn area(&mut self) -> Area {
        [0; 4].map(|_: i32| f32::from_bits(self.word()))
    }

    fn side(&mut self) -> (Vec<(u32, Area)>, String) {
        let (count, long) = (self.word(), self.word() as usize);
        let areas = (0..count).map(|_| (self.word(), self.area())).collect();
        self.1 += long;
        (areas, String::from_utf8(self.0[self.1 - long..self.1].to_vec()).unwrap())
    }
}

fn compare(old: &[u8], new: &[u8]) -> Told {
    let mut held: Option<Opening> = None;
    for bytes in [old, new] {
        let mut file = tempfile::tempfile().unwrap();
        file.write_all(bytes).unwrap();
        file.seek(SeekFrom::Start(0)).unwrap();
        Comparing::open(&mut held, Some(file.into())).unwrap();
    }
    let Some(Opening::Both(mut both)) = held else { panic!("two were opened") };
    let (msg, fd) = both.reply(None).unwrap();
    let mut r = Reader::new(fd);
    let changes = (0..msg.a).map(|_| {
        let moved = r.word() == 1;
        let ((old, was), (new, is)) = (r.side(), r.side());
        Change { moved, was, is, old, new }
    }).collect();
    r.1 += msg.b as usize * 16;
    let pairs: Vec<(u32, u32)> = (0..msg.c).map(|_| (r.word(), r.word())).collect();
    assert_eq!(r.1, r.0.len());
    let mut looks = Vec::new();
    for pair in 0..msg.c {
        let (msg, fd) = both.reply(Some(pair)).unwrap();
        let mut r = Reader::new(fd);
        looks.extend((0..msg.b).map(|_| (pair, [r.area(), r.area()])));
    }
    Told { changes, pairs, looks }
}

type Draw<'a> = &'a dyn Fn(&cairo::Context, usize);

/// Pages of `lines` lines of text, with a head and the number of the page, and what `draw` adds to each.
fn pages(text: &[String], lines: usize, draw: Draw<'_>) -> Vec<u8> {
    let surface = cairo::PdfSurface::for_stream(400.0, 500.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    let all: Vec<&[String]> = text.chunks(lines).collect();
    for (i, page) in all.iter().enumerate() {
        cr.set_source_rgb(0.0, 0.0, 0.0);
        cr.set_font_size(8.0);
        cr.move_to(40.0, 24.0);
        cr.show_text(&format!("Agreement, page {} of {}", i + 1, all.len())).unwrap();
        cr.set_font_size(11.0);
        for (k, line) in page.iter().enumerate() {
            cr.move_to(40.0, 60.0 + 16.0 * f64::from(u32::try_from(k).unwrap()));
            cr.show_text(line).unwrap();
        }
        draw(&cr, i);
        cr.show_page().unwrap();
    }
    drop(cr);
    *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap()
}

fn text() -> Vec<String> {
    (0..90).map(|i| format!("Line {i} says that part {} of the house is for {} people", i * 7 % 31, i * 13 % 17 + 2)).collect()
}

fn nothing(_: &cairo::Context, _: usize) {}

/// Page 1 as a scanner gives it: a picture that lies a little turned.
fn scanned(pdf: &[u8], turn: f64) -> Vec<u8> {
    const DENSE: f64 = 2.6;
    let doc = poppler::Document::from_bytes(&glib::Bytes::from(pdf), None).unwrap();
    let picture = cairo::ImageSurface::create(cairo::Format::Rgb24, 1040, 1300).unwrap();
    let cr = cairo::Context::new(&picture).unwrap();
    cr.set_source_rgb(0.97, 0.97, 0.96);
    cr.paint().unwrap();
    cr.scale(DENSE, DENSE);
    cr.translate(3.0, -2.0);
    cr.rotate(turn);
    doc.page(0).unwrap().render(&cr);
    drop(cr);
    let surface = cairo::PdfSurface::for_stream(400.0, 500.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.scale(1.0 / DENSE, 1.0 / DENSE);
    cr.set_source_surface(&picture, 0.0, 0.0).unwrap();
    cr.paint().unwrap();
    cr.show_page().unwrap();
    drop(cr);
    *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap()
}

#[test]
fn the_same_document_has_no_changes() {
    let _alone = alone();
    let one = pages(&text(), 25, &nothing);
    let told = compare(&one, &one);
    assert!(told.changes.is_empty() && told.looks.is_empty());
    assert_eq!(told.pairs, [(0, 0), (1, 1), (2, 2), (3, 3)]);
}

#[test]
fn words_are_found_wherever_the_text_went() {
    let _alone = alone();
    let old = text();
    let mut new = old.clone();
    new[40] = new[40].replace("people", "guests");
    new.insert(3, "Nobody may smoke in the hall at any time".into());
    let part: Vec<String> = new.drain(60..64).collect();
    new.splice(20..20, part);
    // More lines on a page, so that all of it stands somewhere else.
    let told = compare(&pages(&old, 25, &nothing), &pages(&new, 28, &nothing));
    let mut said: Vec<(bool, &str, &str)> = told.changes.iter().map(|c| (c.moved, c.was.as_str(), c.is.as_str())).collect();
    said.sort_by_key(|s| (s.0, s.1.len()));
    assert_eq!(said.len(), 3, "{said:?}");
    assert_eq!(said[0], (false, "", "Nobody may smoke in the hall at any time"));
    assert_eq!(said[1], (false, "people", "guests"));
    assert!(said[2].0 && said[2].1 == said[2].2);
    let inserted = told.changes.iter().find(|c| c.was.is_empty()).unwrap();
    assert_eq!((inserted.new[0].0, inserted.new.len(), inserted.old.len()), (0, 1, 1));
    assert!((inserted.old[0].1[2] - inserted.old[0].1[0]).abs() < 0.1, "a place, not a box");
    assert!(told.looks.is_empty(), "{:?}", told.looks);
}

#[test]
fn what_is_drawn_counts_too() {
    let _alone = alone();
    let line = |cr: &cairo::Context, i: usize| {
        if i == 1 {
            cr.set_source_rgb(0.1, 0.2, 0.7);
            cr.rectangle(250.0, 470.0, 60.0, 12.0);
            cr.fill().unwrap();
        }
    };
    let told = compare(&pages(&text(), 25, &nothing), &pages(&text(), 25, &line));
    assert!(told.changes.is_empty());
    let [(1, [was, is])] = told.looks[..] else { panic!("{:?}", told.looks) };
    assert_eq!(was, is);
    assert!((is[0] - 250.0).abs() < 3.0 && (is[3] - 482.0).abs() < 3.0, "{is:?}");
}

#[test]
fn a_page_that_was_turned_is_one_change() {
    let _alone = alone();
    let one = pages(&text(), 25, &nothing);
    let doc = poppler::Document::from_bytes(&glib::Bytes::from(&one), None).unwrap();
    let surface = cairo::PdfSurface::for_stream(400.0, 500.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for i in 0..doc.n_pages() {
        let turn = i == 1;
        surface.set_size(if turn { 500.0 } else { 400.0 }, if turn { 400.0 } else { 500.0 }).unwrap();
        cr.save().unwrap();
        if turn {
            cr.translate(500.0, 0.0);
            cr.rotate(std::f64::consts::FRAC_PI_2);
        }
        doc.page(i).unwrap().render(&cr);
        cr.restore().unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    let turned = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let told = compare(&one, &turned);
    let said: Vec<_> = told.changes.iter().map(|c| (c.moved, &c.was, &c.is)).collect();
    assert!(said.is_empty(), "{said:?}");
    let [(1, [was, is])] = told.looks[..] else { panic!("{:?}", told.looks) };
    assert_eq!((was[2], was[3], is[2], is[3]), (400.0, 500.0, 500.0, 400.0));
}

#[test]
fn a_digit_changed_before_it_was_printed_and_scanned_is_found() {
    let _alone = alone();
    let old = text();
    let mut new = old.clone();
    let first = pages(&old, 25, &nothing);
    let told = compare(&first, &scanned(&first, 0.008));
    assert!(told.looks.is_empty(), "{:?}", told.looks);
    new[12] = new[12].replacen("12", "17", 1);
    let told = compare(&first, &scanned(&pages(&new, 25, &nothing), 0.008));
    let [(0, [was, _])] = told.looks[..] else { panic!("{:?}", told.looks) };
    // Line 13: its foot stands at 60 + 12 * 16.
    assert!(was[1] > 240.0 && was[3] < 256.0 && was[2] < 90.0, "{was:?}");
    // The other way round it is the same place.
    let told = compare(&scanned(&pages(&new, 25, &nothing), -0.008), &first);
    let [(0, [_, is])] = told.looks[..] else { panic!("{:?}", told.looks) };
    assert!(is[1] > 240.0 && is[3] < 256.0 && is[2] < 90.0, "{is:?}");
}
