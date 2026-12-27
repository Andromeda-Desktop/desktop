//! What a page says, in the order it is read.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::flow::{After, Flow, Kind, goes_on};

type Line<'a> = (f64, f64, f64, &'a str);

/// Pages of 500 x 700 with these lines: x, y, size and words.
fn pages(all: &[Vec<Line>]) -> Doc {
    let surface = cairo::PdfSurface::for_stream(500.0, 700.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for page in all {
        for &(x, y, size, text) in page {
            cr.set_font_size(size);
            cr.move_to(x, y);
            cr.show_text(text).unwrap();
        }
        cr.show_page().unwrap();
    }
    drop(cr);
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    Doc::open(bytes, b"").unwrap()
}

#[test]
fn a_page_is_read_by_paragraphs_without_its_head_and_number() {
    let page = |n: &'static str, first: &'static str| {
        vec![
            (50.0, 30.0, 8.0, "Library handbook"),
            (50.0, 100.0, 11.0, first),
            (50.0, 114.0, 11.0, "one takes books home, for a month at the most, and then no lon-"),
            (50.0, 128.0, 11.0, "ger than a week."),
            (50.0, 170.0, 11.0, "The second paragraph is short."),
            (245.0, 670.0, 8.0, n),
        ]
    };
    let doc = pages(&[page("1", "Whoever has a card of this library or any other of the town may"), page("2", "Readers of other towns can ask for a card at the desk, and with"), page("3", "Children get a card of their own when they are six, and with that")]);
    let said = Flow::default().page(&doc, 1);
    let texts: Vec<&str> = said.iter().map(|s| s.text.as_str()).collect();
    assert_eq!(texts, [
        "Readers of other towns can ask for a card at the desk, and with one takes books home, for a month at the most, and then no longer than a week.",
        "The second paragraph is short.",
    ]);
    // Each word knows where it stands; one that a line's end parts stands in two places.
    let first = &said[0];
    let word = |n: usize| &first.text[first.words[n].at.clone()];
    assert_eq!((word(0), word(2), word(14)), ("Readers", "other", "one"));
    let parted: Vec<_> = first.words.iter().filter(|w| first.text[w.at.clone()].contains("lon") || first.text[w.at.clone()].contains("ger")).collect();
    assert_eq!(parted.len(), 2);
    assert!(parted[0].area[0] > 300.0 && parted[1].area[0] < 60.0 && parted[1].area[1] > parted[0].area[1] + 10.0);
}

#[test]
fn a_sentence_goes_on_in_the_next_column() {
    let left = ["The library lends books, films and tools to all", "who live in the town. It is open on six days of the", "week, and on Sundays the reading room is for", "groups that have asked for it, for talks and for"];
    let right = ["music. Whoever wants to use it asks at the desk", "at least a week before, and says how many come,", "so that there are chairs for all of them. There is", "no charge for groups of the town."];
    let mut lines: Vec<Line> = Vec::new();
    for (i, (l, r)) in left.iter().zip(right).enumerate() {
        #[allow(clippy::cast_precision_loss)]
        let y = 100.0 + 14.0 * i as f64;
        lines.push((40.0, y, 9.0, l));
        lines.push((270.0, y, 9.0, r));
    }
    let said = Flow::default().page(&pages(&[lines]), 0);
    assert_eq!(said.len(), 2);
    assert!(said[0].text.ends_with("for talks and for") && said[1].text.starts_with("music."));
    assert_eq!((said[0].after, said[1].after), (After::Break, After::Same));
}

#[test]
fn a_text_goes_on_when_its_sentence_is_open() {
    assert!(goes_on("for talks and for", "music. Whoever"));
    assert!(goes_on("नेपाल राष्ट्र बैंक", "ऐन, २०५८"));
    assert!(!goes_on("for talks.", "music"));
    assert!(!goes_on("Opening hours", "The library"));
    assert!(!goes_on("भएको छ।", "यस ऐन"));
    assert!(!goes_on("Total", "1,200"));
}

#[test]
fn a_page_is_blocks_that_flow() {
    let doc = pages(&[vec![
        (50.0, 60.0, 22.0, "The reading room"),
        (50.0, 100.0, 11.0, "Whoever has a card of this library or any other of the town may take books"),
        (50.0, 114.0, 11.0, "home, for a month at the most."),
        (50.0, 150.0, 11.0, "• Children get a card of their own."),
        (50.0, 200.0, 14.0, "Late books"),
        (50.0, 230.0, 11.0, "Bring them back when you can, and tell the desk whether the book is still whole."),
        (50.0, 640.0, 8.0, "1 The desk is open until six."),
    ]]);
    let blocks = Flow::default().blocks(&doc, 0);
    let told: Vec<(Kind, &str)> = blocks.iter().map(|b| (b.kind, b.text.as_str())).collect();
    assert_eq!(told, [
        (Kind::Heading(1), "The reading room"),
        (Kind::Text, "Whoever has a card of this library or any other of the town may take books home, for a month at the most."),
        (Kind::Item, "• Children get a card of their own."),
        (Kind::Heading(3), "Late books"),
        (Kind::Text, "Bring them back when you can, and tell the desk whether the book is still whole."),
        (Kind::Note, "1 The desk is open until six."),
    ]);
    for b in &blocks {
        assert!(b.words.iter().all(|w| b.text.get(w.at.clone()).is_some()));
    }
}

#[test]
fn a_sentence_that_ends_in_the_next_column_is_one_block() {
    let mut page: Vec<Line> = Vec::new();
    let left = ["The library lends books to all who", "live in the town and to all who work", "here, for a month at the most, and", "after that for one more week when", "nobody else has asked for the book", "and the desk has been told about it"];
    let right = ["in time. Films go home for a week,", "and games for two. Newspapers stay", "in the reading room, where all can", "read them until six in the evening", "from Monday to Friday, and until", "one in the afternoon on Saturday."];
    for (i, (l, r)) in left.iter().zip(right).enumerate() {
        #[allow(clippy::cast_precision_loss)]
        let y = 100.0 + 14.0 * i as f64;
        page.push((40.0, y, 11.0, l));
        page.push((270.0, y, 11.0, r));
    }
    let blocks = Flow::default().blocks(&pages(&[page]), 0);
    assert_eq!(blocks.len(), 1, "{blocks:?}");
    assert!(blocks[0].text.contains("told about it in time. Films"), "{}", blocks[0].text);
    let last = blocks[0].words.last().unwrap();
    assert_eq!(&blocks[0].text[last.at.clone()], "Saturday.");
    assert!(last.area[0] > 270.0);
}

#[test]
fn an_accent_before_its_letter_goes_on_it() {
    let doc = pages(&[vec![(50.0, 100.0, 11.0, "A na\u{a8}ıve caf\u{b4}e, and 5 \u{b4} 6.")]]);
    assert_eq!(Flow::default().blocks(&doc, 0)[0].text, "A naïve café, and 5 \u{b4} 6.");
}

#[test]
fn a_title_that_counts_is_no_head_of_the_page() {
    let page = |title: &'static str, text: &'static str| vec![(50.0, 60.0, 22.0, title), (50.0, 300.0, 11.0, text)];
    let doc = pages(&[
        page("Chapter 1", "Whoever has a card of this library may take three books home at once."),
        page("Chapter 2", "Films go home for a week, and games for two."),
        page("Chapter 3", "Newspapers stay in the reading room, where all can read them."),
        page("Chapter 4", "The garden is open to all, and nobody may smoke there."),
    ]);
    let blocks = Flow::default().blocks(&doc, 1);
    assert_eq!((blocks[0].kind, blocks[0].text.as_str()), (Kind::Heading(1), "Chapter 2"));
    assert_eq!(Flow::default().page(&doc, 1)[0].text, "Chapter 2");
}
