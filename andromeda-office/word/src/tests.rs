//! What must hold for every file: nothing that nobody touched is lost, what is saved reads as what is shown, nothing
//! breaks on a broken file, and a change can be taken back to the first byte. The files are made here.

use crate::words::{Case, Like};
use crate::pen::{Key, Look, Press, Rub};
use crate::{Error, Word};
use std::io::{Cursor, Read, Write};
use zip::write::SimpleFileOptions;
use zip::{ZipArchive, ZipWriter};

const HEAD: &str = r#"<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" xmlns:w14="http://schemas.microsoft.com/office/word/2010/wordml" xmlns:odd="urn:nobody-knows-this"><w:body>"#;
const TAIL: &str = r#"<w:sectPr odd:keep="1"><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="708" w:footer="708" w:gutter="0"/></w:sectPr></w:body></w:document>"#;

/// A bit of everything that stands in the way of a change.
const BODY: &str = r#"<w:p w14:paraId="00000001"><w:pPr><w:pStyle w:val="Heading1"/></w:pPr><w:bookmarkStart w:id="0" w:name="top"/><w:r><w:t>A heading</w:t></w:r><w:bookmarkEnd w:id="0"/></w:p>
<w:p odd:mine="yes"><w:r><w:rPr><w:b/><odd:glow>7</odd:glow></w:rPr><w:t xml:space="preserve">Bold </w:t></w:r><w:r><w:t>and plain &amp; &lt;more&gt;</w:t></w:r><w:r><w:tab/><w:t>after a tab</w:t><w:br/><w:t>a new line</w:t></w:r></w:p>
<w:p><w:r><w:t xml:space="preserve">See </w:t></w:r><w:hyperlink r:id="rId9"><w:r><w:rPr><w:rStyle w:val="Hyperlink"/></w:rPr><w:t>this page</w:t></w:r></w:hyperlink><w:r><w:t xml:space="preserve"> or page </w:t></w:r><w:r><w:fldChar w:fldCharType="begin"/></w:r><w:r><w:instrText xml:space="preserve"> PAGE </w:instrText></w:r><w:r><w:fldChar w:fldCharType="separate"/></w:r><w:r><w:t>1</w:t></w:r><w:r><w:fldChar w:fldCharType="end"/></w:r><w:r><w:t>.</w:t></w:r></w:p>
<w:p><w:r><w:rPr><w:rFonts w:ascii="Mangal" w:hAnsi="Mangal" w:cs="Mangal"/><w:cs/></w:rPr><w:t>नेपालको संविधान</w:t></w:r><w:r><w:t xml:space="preserve"> in English</w:t></w:r></w:p>
<w:p><w:r><w:rPr><w:rFonts w:ascii="Preeti" w:hAnsi="Preeti"/></w:rPr><w:t>g]kfn ;/sf/</w:t></w:r></w:p>
<w:p><w:pPr><w:bidi/></w:pPr><w:r><w:rPr><w:rtl/></w:rPr><w:t>مرحبا بالعالم</w:t></w:r></w:p>
<w:p><w:r><w:t xml:space="preserve">Kept </w:t></w:r><w:ins w:id="5" w:author="R" w:date="2026-01-01T00:00:00Z"><w:r><w:t>new </w:t></w:r></w:ins><w:del w:id="6" w:author="R" w:date="2026-01-01T00:00:00Z"><w:r><w:delText>old </w:delText></w:r></w:del><w:r><w:t>words</w:t></w:r></w:p>
<w:p/>
<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/></w:tblPr><w:tblGrid><w:gridCol w:w="4000"/><w:gridCol w:w="4000"/></w:tblGrid><w:tr><w:tc><w:tcPr><w:tcW w:w="4000" w:type="dxa"/></w:tcPr><w:p><w:r><w:t>One</w:t></w:r></w:p></w:tc><w:tc><w:tcPr><w:tcW w:w="4000" w:type="dxa"/></w:tcPr><w:p><w:r><w:t>Two</w:t></w:r></w:p><w:p><w:r><w:t>Three</w:t></w:r></w:p></w:tc></w:tr></w:tbl>
<w:sdt><w:sdtPr><w:alias w:val="A box"/></w:sdtPr><w:sdtContent><w:p><w:r><w:t>In a control</w:t></w:r></w:p></w:sdtContent></w:sdt>
<w:p><w:pPr><w:numPr><w:ilvl w:val="0"/><w:numId w:val="1"/></w:numPr></w:pPr><w:r><w:t>An item</w:t></w:r></w:p>
<w:p><w:r><w:t>The end</w:t></w:r></w:p>"#;

const STYLES: &str = r#"<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/></w:style><w:style w:type="paragraph" w:styleId="Heading1"><w:name w:val="heading 1"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/><w:pPr><w:keepNext/></w:pPr><w:rPr><w:b/><w:sz w:val="32"/></w:rPr></w:style><w:style w:type="character" w:styleId="Hyperlink"><w:name w:val="Hyperlink"/><w:rPr><w:u w:val="single"/></w:rPr></w:style></w:styles>"#;
const LISTS: &str = r#"<w:numbering xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:abstractNum w:abstractNumId="0"><w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="decimal"/><w:lvlText w:val="%1."/></w:lvl></w:abstractNum><w:num w:numId="1"><w:abstractNumId w:val="0"/></w:num></w:numbering>"#;

fn made(body: &str) -> Vec<u8> {
    let mut zip = ZipWriter::new(Cursor::new(Vec::new()));
    let document = format!("{HEAD}{body}{TAIL}");
    for (name, text) in [
        ("[Content_Types].xml", r#"<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/><Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/><Override PartName="/word/numbering.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml"/></Types>"#),
        ("_rels/.rels", r#"<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>"#),
        ("word/_rels/document.xml.rels", r#"<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/><Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering" Target="numbering.xml"/><Relationship Id="rId9" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink" Target="https://example.org/" TargetMode="External"/></Relationships>"#),
        ("word/document.xml", document.as_str()),
        ("word/styles.xml", STYLES),
        ("word/numbering.xml", LISTS),
        ("odd/thing.bin", "nobody knows what this is"),
    ] {
        zip.start_file(name, SimpleFileOptions::default()).unwrap();
        zip.write_all(text.as_bytes()).unwrap();
    }
    zip.finish().unwrap().into_inner()
}

fn part(file: &[u8], name: &str) -> String {
    let mut out = String::new();
    ZipArchive::new(Cursor::new(file)).unwrap().by_name(name).unwrap().read_to_string(&mut out).unwrap();
    out
}

fn body(word: &Word) -> String {
    part(&word.save().unwrap(), "word/document.xml")
}

/// Puts the caret after the words `after`.
fn caret(word: &mut Word, after: &str) {
    let paths = word.doc.para_paths(wordcraft_doc::StoryRef::Body);
    for path in paths {
        let text = &word.doc.para(wordcraft_doc::StoryRef::Body, &path).unwrap().text;
        if let Some(at) = text.find(after) {
            let off = at + after.len();
            assert!(word.go(&format!("{path}:{off} {path}:{off}")));
            return;
        }
    }
    panic!("no {after}");
}

/// The saved file says what is shown.
fn agrees(word: &Word) {
    let again = Word::open(&word.save().unwrap(), None).unwrap();
    assert_eq!(again.doc.body, word.doc.body);
}

#[test]
fn an_untouched_file_is_saved_as_it_was() {
    let file = made(BODY);
    let word = Word::open(&file, None).unwrap();
    assert!(word.writable() && !word.changed());
    assert_eq!(word.save().unwrap(), file);
}

#[test]
fn typing_changes_its_own_place_and_nothing_else() {
    let file = made(BODY);
    let mut word = Word::open(&file, None).unwrap();
    caret(&mut word, "plain & ");
    assert!(word.write("much "));
    let saved = word.save().unwrap();
    assert_eq!(part(&saved, "word/document.xml"), part(&file, "word/document.xml").replace("plain &amp; &lt;", "plain &amp; much &lt;"));
    for name in ["[Content_Types].xml", "word/styles.xml", "word/numbering.xml", "odd/thing.bin"] {
        assert_eq!(part(&saved, name), part(&file, name));
    }
    agrees(&word);
}

#[test]
fn letters_of_another_script_get_a_run_of_their_own() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    caret(&mut word, "Bold ");
    assert!(word.write("राम "));
    assert!(body(&word).contains(r#"<w:rPr><w:b/><w:cs/><odd:glow>7</odd:glow></w:rPr><w:t xml:space="preserve">राम </w:t>"#), "{}", body(&word));
    agrees(&word);
    caret(&mut word, "संविधान");
    assert!(word.write("को"));
    assert!(body(&word).contains("<w:t>नेपालको संविधानको</w:t>"));
    agrees(&word);
    caret(&mut word, "g]kfn");
    assert!(word.write("sf]"));
    assert!(body(&word).contains("g]kfnsf] ;/sf/"));
    agrees(&word);
}

#[test]
fn a_struck_word_takes_no_new_letters() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    caret(&mut word, "old ");
    assert!(word.write("x"));
    assert!(!body(&word).contains("<w:delText>old x") && body(&word).contains("<w:delText>old </w:delText>"));
    agrees(&word);
}

#[test]
fn enter_after_a_heading_goes_on_plain_and_ends_an_empty_item() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    caret(&mut word, "A heading");
    word.key(Key::End, false);
    assert!(word.enter() && word.write("Text"));
    assert_eq!(word.looks().style, "Normal");
    agrees(&word);
    caret(&mut word, "An item");
    assert!(word.enter());
    assert_eq!(body(&word).matches("<w:numPr>").count(), 2);
    assert!(word.enter());
    assert_eq!(body(&word).matches("<w:numPr>").count(), 1);
    agrees(&word);
}

#[test]
fn looks_go_where_they_belong() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    caret(&mut word, "and ");
    word.key(Key::WordRight, true);
    assert_eq!(word.selected().trim(), "plain");
    for look in [Look::Italic(true), Look::Size(14.0), Look::Font("Arial".into()), Look::Color(Some([200, 0, 16]))] {
        assert!(word.look(&look));
    }
    let now = body(&word);
    assert!(now.contains(r#"<w:rPr><w:rFonts w:ascii="Arial" w:hAnsi="Arial" w:cs="Arial"/><w:i/><w:iCs/><w:color w:val="C80010"/><w:sz w:val="28"/><w:szCs w:val="28"/></w:rPr>"#), "{now}");
    assert!(word.looks().italic);
    agrees(&word);
    assert!(word.look(&Look::Align(1)));
    assert_eq!(word.looks().align, 1);
    agrees(&word);
    // With nothing selected, what is typed next looks so.
    caret(&mut word, "The end");
    assert!(word.look(&Look::Bold(true)) && word.looks().bold && word.write("!"));
    assert!(body(&word).contains("<w:rPr><w:b/><w:bCs/></w:rPr><w:t>!</w:t>"));
    agrees(&word);
}

#[test]
fn a_word_is_one_step_back() {
    let file = made(BODY);
    let mut word = Word::open(&file, None).unwrap();
    caret(&mut word, "The end");
    for c in [" ", "n", "o", "w", " ", "s", "o"] {
        assert!(word.write(c));
    }
    assert!(word.turn_back(false));
    assert!(body(&word).contains("The end now<"));
    assert!(word.turn_back(false));
    assert!(!word.turn_back(false));
    assert_eq!(body(&word), part(&file, "word/document.xml"));
    assert!(word.turn_back(true) && word.turn_back(true) && body(&word).contains("The end now so<"));
    agrees(&word);
}

/// Writes as somebody does who presses everything.
#[test]
fn whatever_is_pressed_the_file_says_what_is_shown() {
    let file = made(BODY);
    for seed in 1..=60u64 {
        let mut state = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1;
        let mut roll = move |n: usize| {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            usize::try_from(state % n as u64).unwrap()
        };
        let mut word = Word::open(&file, None).unwrap();
        for _ in 0..12 {
            #[allow(clippy::cast_precision_loss)]
            let (x, y) = (60.0 + roll(420) as f64, 60.0 + roll(420) as f64);
            word.press(0, x, y, [Press::Caret, Press::Word, Press::Paragraph][roll(3)]);
            for _ in 0..roll(3) {
                word.key(Key::ALL[roll(14)], roll(2) == 0);
            }
            assert!(word.caret().is_some());
            match roll(8) {
                0 | 1 => word.write(["a", "two words", "क", "one\ntwo", "م"][roll(5)]),
                2 => word.enter(),
                3 => word.rub(Rub::Back),
                4 => word.rub([Rub::Forward, Rub::WordBack, Rub::WordForward][roll(3)]),
                5 => word.look(&[Look::Bold(true), Look::Size(9.0), Look::Plain][roll(3)]),
                6 => word.look(&[Look::Align(2), Look::Indent(1), Look::Style("Heading1".into())][roll(3)]),
                _ => word.turn_back(roll(3) == 0),
            };
            agrees(&word);
        }
        while word.turn_back(false) {}
        assert_eq!(body(&word), part(&file, "word/document.xml"), "seed {seed}");
    }
}

#[test]
fn a_broken_file_is_told_and_breaks_nothing() {
    let file = made(BODY);
    assert_eq!(Word::open(b"", None).err(), Some(Error::NotWord));
    assert_eq!(Word::open(b"PK\x03\x04 and no more", None).err(), Some(Error::Damaged));
    for cut in (0..file.len()).step_by(97) {
        let _ = Word::open(&file[..cut], None);
    }
    // The XML itself, cut and mixed up.
    let whole = part(&file, "word/document.xml");
    let inside = whole.strip_prefix(HEAD).unwrap().strip_suffix(TAIL).unwrap();
    for (i, _) in inside.char_indices().step_by(61) {
        for broken in [inside[..i].to_owned(), format!("{}{}", &inside[i..], &inside[..i]), inside.replacen("</w:", "<w:", i % 40)] {
            if let Ok(mut word) = Word::open(&made(&broken), None) {
                word.press(0, 200.0, 200.0, Press::Caret);
                word.write("x");
                word.enter();
                word.rub(Rub::Back);
                let _ = word.save();
            }
        }
    }
}

/// Where the line stands that holds `said`: the page, from 0, and how far down.
fn line(word: &mut Word, said: &str) -> (usize, f64) {
    caret(word, said);
    let (page, at) = word.caret().unwrap();
    (page, at[1])
}

fn lines(n: usize) -> String {
    (0..n).map(|i| format!("<w:p><w:r><w:t>Filler {i}</w:t></w:r></w:p>")).collect()
}

const NEW: &str = r#"<w:settings xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:compat><w:compatSetting w:name="compatibilityMode" w:uri="http://schemas.microsoft.com/office/word" w:val="15"/></w:compat></w:settings>"#;

/// `made`, with the settings of Word 2013 and later.
fn made_new(body: &str) -> Vec<u8> {
    let old = made(body);
    let (mut from, mut zip) = (ZipArchive::new(Cursor::new(&old)).unwrap(), ZipWriter::new(Cursor::new(Vec::new())));
    for i in 0..from.len() {
        let mut f = from.by_index(i).unwrap();
        let (name, mut text) = (f.name().unwrap().into_owned(), String::new());
        f.read_to_string(&mut text).unwrap();
        if name == "word/_rels/document.xml.rels" {
            text = text.replace("</Relationships>", r#"<Relationship Id="rId3" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings" Target="settings.xml"/></Relationships>"#);
        }
        zip.start_file(name, SimpleFileOptions::default()).unwrap();
        zip.write_all(text.as_bytes()).unwrap();
    }
    zip.start_file("word/settings.xml", SimpleFileOptions::default()).unwrap();
    zip.write_all(NEW.as_bytes()).unwrap();
    zip.finish().unwrap().into_inner()
}

// What the next four say was seen in pages that Word itself made.

#[test]
fn a_box_around_letters_makes_room_for_itself() {
    let room = |border: &str| {
        let r = format!(r#"<w:r><w:rPr>{border}</w:rPr><w:t>Boxed</w:t></w:r>"#);
        let mut word = Word::open(&made(&format!("<w:p>{r}</w:p><w:p><w:r><w:t>Below</w:t></w:r></w:p>")), None).unwrap();
        line(&mut word, "Below").1
    };
    let more = room(r#"<w:bdr w:val="single" w:sz="8" w:space="2" w:color="FF0000"/>"#) - room("");
    assert!((more - 6.0).abs() < 0.05, "{more}"); // a line of 1 and a gap of 2, above and below
}

#[test]
fn a_table_that_stands_in_the_text_goes_on_on_the_next_page() {
    let rows: String = (0..24).map(|i| format!(r#"<w:tr><w:trPr><w:trHeight w:val="500"/></w:trPr><w:tc><w:tcPr><w:tcW w:w="5000" w:type="dxa"/></w:tcPr><w:p><w:r><w:t>Row {i}.</w:t></w:r></w:p></w:tc></w:tr>"#)).collect();
    let table = format!(r#"<w:tbl><w:tblPr><w:tblpPr w:leftFromText="180" w:rightFromText="180" w:vertAnchor="text" w:tblpY="1"/><w:tblW w:w="5000" w:type="dxa"/></w:tblPr><w:tblGrid><w:gridCol w:w="5000"/></w:tblGrid>{rows}</w:tbl>"#);
    let body = format!("{}{table}<w:p><w:r><w:t>After</w:t></w:r></w:p>", lines(20));
    let mut word = Word::open(&made_new(&body), None).unwrap();
    assert_eq!(line(&mut word, "Row 0.").0, 0);
    assert_eq!(line(&mut word, "Row 23.").0, 1);
    // Before Word 2013 it moved whole.
    let mut word = Word::open(&made(&body), None).unwrap();
    assert_eq!(line(&mut word, "Row 0.").0, 1);
}

#[test]
fn a_cell_that_goes_on_keeps_the_space_before_its_next_paragraph() {
    let inside: String = (0..40).map(|i| format!(r#"<w:p><w:pPr><w:spacing w:before="400"/></w:pPr><w:r><w:t>Inside {i}.</w:t></w:r></w:p>"#)).collect();
    let body = format!(r#"<w:tbl><w:tblPr><w:tblW w:w="5000" w:type="dxa"/></w:tblPr><w:tblGrid><w:gridCol w:w="5000"/></w:tblGrid><w:tr><w:tc><w:tcPr><w:tcW w:w="5000" w:type="dxa"/></w:tcPr>{inside}</w:tc></w:tr></w:tbl><w:p/>"#);
    let mut word = Word::open(&made_new(&body), None).unwrap();
    let first = (0..40).find(|i| line(&mut word, &format!("Inside {i}.")).0 == 1).unwrap();
    let down = line(&mut word, &format!("Inside {first}.")).1 - 72.0;
    assert!((20.0..21.0).contains(&down), "{down}");
}

#[test]
fn a_file_without_styles_looks_as_words_own_new_document() {
    let old = made("<w:p><w:r><w:t>One</w:t></w:r></w:p><w:p><w:r><w:t>Two</w:t></w:r></w:p>");
    let (mut from, mut zip) = (ZipArchive::new(Cursor::new(&old)).unwrap(), ZipWriter::new(Cursor::new(Vec::new())));
    for i in 0..from.len() {
        let mut f = from.by_index(i).unwrap();
        let (name, mut text) = (f.name().unwrap().into_owned(), String::new());
        f.read_to_string(&mut text).unwrap();
        if name != "word/styles.xml" {
            zip.start_file(name, SimpleFileOptions::default()).unwrap();
            zip.write_all(text.as_bytes()).unwrap();
        }
    }
    let mut word = Word::open(&zip.finish().unwrap().into_inner(), None).unwrap();
    let apart = line(&mut word, "Two").1 - line(&mut word, "One").1;
    assert!((24.0..27.5).contains(&apart), "{apart}"); // 12 points of Aptos at 1.16, and 8 points between
}

#[test]
fn the_styles_are_listed_with_their_looks() {
    let word = Word::open(&made(BODY), None).unwrap();
    let styles = word.styles();
    assert_eq!(styles[0].name, "Normal");
}

#[test]
fn words_are_replaced_everywhere_in_one_step() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    let before = body(&word);
    let like = Like::default();
    assert_eq!(word.seek("THE END", like, false), Some((1, 1)));
    assert_eq!(word.selected(), "The end");
    assert_eq!(word.seek("the end", Like { case: true, ..like }, false), None);
    assert_eq!(word.replace_all("nobody wrote this", "x", like), 0);
    let many = word.seek("e", like, false).unwrap().0;
    assert!(many > 5);
    assert_eq!(word.replace_all("e", "ee", like), many);
    agrees(&word);
    assert_eq!(word.seek("ee", like, false).unwrap().0, many);
    assert!(word.turn_back(false));
    assert_eq!(body(&word), before);
    assert_eq!(word.replace_all("n", "", Like { whole: true, ..like }), 0);
}

#[test]
fn several_looks_are_one_step() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    word.seek("The end", Like::default(), false).unwrap();
    assert!(word.dress(&[Look::Bold(true), Look::Size(20.0), Look::Align(1)]));
    let looks = word.looks();
    assert!(looks.bold && looks.align == 1 && (looks.size - 20.0).abs() < 0.01);
    agrees(&word);
    assert!(word.turn_back(false));
    assert!(!word.looks().bold && !word.can_turn_back(false));
}

#[test]
fn letters_change_their_case_and_keep_their_looks() {
    let mut word = Word::open(&made(BODY), None).unwrap();
    for (case, said) in [(Case::Upper, "THE END"), (Case::Words, "The End"), (Case::Lower, "the end"), (Case::Sentence, "The end")] {
        word.seek("The end", Like::default(), false).unwrap();
        assert!(word.recase(case));
        assert_eq!(word.selected(), said);
        agrees(&word);
    }
    word.key(Key::All, false);
    assert!(word.recase(Case::Upper));
    agrees(&word);
    let words = word.count_words();
    assert!(words.0 > 10 && words.1 > words.0);
}
