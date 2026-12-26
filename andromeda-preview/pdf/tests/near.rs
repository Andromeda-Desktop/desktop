//! Words typed on a page look like the text around them.

use andromeda_pdf::marks::{self, New};
use andromeda_pdf::near::{Type, near};
use andromeda_pdf::object::{Dict, Obj};
use andromeda_pdf::{Doc, letters};

/// A page with `content` drawn in Times (F1), Times bold (F2) and Helvetica (F3).
fn page(content: &str) -> Doc {
    let mut out = b"%PDF-1.7\n".to_vec();
    let mut at = Vec::new();
    let font = |base: &str| format!("<< /Type /Font /Subtype /Type1 /BaseFont /{base} /Encoding /WinAnsiEncoding >>");
    let objects = [
        "<< /Type /Catalog /Pages 2 0 R >>".to_owned(),
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>".to_owned(),
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Contents 4 0 R /Resources << /Font << /F1 5 0 R /F2 6 0 R /F3 7 0 R >> >> >>".to_owned(),
        format!("<< /Length {} >>\nstream\n{content}\nendstream", content.len()),
        font("Times-Roman"),
        font("Times-Bold"),
        font("Helvetica"),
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
    out.extend_from_slice(format!("trailer\n<< /Root 1 0 R /Size 8 >>\nstartxref\n{xref}\n%%EOF").as_bytes());
    Doc::open(out, b"").unwrap()
}

const FORM: &str = "BT /F2 26 Tf 20 260 Td (Agreement) Tj ET \
    BT /F2 11 Tf 20 200 Td (Name:) Tj /F1 11 Tf ( ________________) Tj ET \
    BT /F1 11 Tf 20 180 Td (The rent is due on the first day of the month.) Tj 0 -14 Td (Both keep a copy.) Tj ET \
    BT 0.1 0.2 0.6 rg /F3 9 Tf 20 100 Td (Office use) Tj ET \
    BT 0.7 g /F1 7 Tf 20 50 Td (write here) Tj ET";

#[test]
fn typed_words_take_the_look_of_their_line() {
    let doc = page(FORM);
    let at = doc.pages()[0];
    // On the rule after a bold label: its size and family, not its weight, and the same line.
    let (kind, line) = near(&doc, &at, 70.0, 98.0);
    assert_eq!((kind.font, kind.size, kind.bold, kind.rgb, line), (5, 11.0, false, 0, Some(100.0)));
    // Beside words of another kind and colour.
    let (kind, line) = near(&doc, &at, 80.0, 198.0);
    assert_eq!((kind.font, kind.size, kind.rgb, line), (7, 9.0, 0x1a_33_99, Some(200.0)));
    // Pale small print is a hint: its size and line, not its colour.
    let (kind, line) = near(&doc, &at, 80.0, 248.0);
    assert_eq!((kind.font, kind.size, kind.rgb, line), (5, 7.0, 0, Some(250.0)));
    // Under a title, and far from everything: as most of the page.
    for (x, y) in [(20.0, 60.0), (350.0, 160.0)] {
        let (kind, line) = near(&doc, &at, x, y);
        assert_eq!((kind.font, kind.size, kind.bold, line), (5, 11.0, false, None), "at {x}, {y}");
    }
}

#[test]
fn an_empty_page_has_a_plain_look() {
    let doc = page("");
    assert_eq!(near(&doc, &doc.pages()[0], 10.0, 10.0), (Type::default(), None));
}

#[test]
fn both_scripts_stand_on_one_line_at_one_size() {
    let mut doc = page(FORM);
    let at = doc.pages()[0];
    let (kind, line) = near(&doc, &at, 70.0, 98.0);
    let id = marks::add(&mut doc, 0, &New::Text((70.0, line.unwrap()), "Pankaj पंकज", &kind), kind.rgb).unwrap();
    assert_eq!(marks::typed(&doc, id).unwrap().0.font, 5);
    let all = letters::letters(&doc, &at);
    let typed: Vec<_> = all.all.iter().filter(|l| l.x >= 70.0 && (l.y - 100.0).abs() < 1.0 && !matches!(all.says(l), "_" | " ")).collect();
    let latin: String = typed.iter().filter(|l| (l.size - 11.0).abs() < 0.05).map(|l| all.says(l)).collect();
    assert!(latin.starts_with("Pankaj"), "{latin}");
    // The Latin letters are the file's own font, so it holds no other copy of them.
    assert!(typed.iter().filter(|l| all.says(l) == "P").all(|l| matches!(all.fonts[l.font].resource, Obj::Ref((5, 0)))));
    let nepali: Vec<_> = typed.iter().filter(|l| all.says(l).chars().any(|c| ('\u{900}'..'\u{97f}').contains(&c))).collect();
    assert!(!nepali.is_empty());
    assert!(nepali.iter().all(|l| (l.y - 100.0).abs() < 0.1 && (9.0..14.0).contains(&l.size)), "{nepali:?}");
}

#[test]
fn a_font_that_lost_letters_writes_only_what_it_has() {
    use andromeda_pdf::fonts::Font;
    let doc = page("");
    let widths: Vec<Obj> = (0..26).map(|i| Obj::Int(if i < 3 { 500 } else { 0 })).collect();
    let font = Dict::new().with("Type", "Font").with("Subtype", "TrueType").with("BaseFont", "Someone").with("FirstChar", 97)
        .with("Widths", widths).with("Encoding", "WinAnsiEncoding");
    let font = Font::read(&doc, &font);
    assert_eq!(font.encode("cab"), Some(b"cab".to_vec()));
    assert_eq!(font.encode("cabd"), None);
}

#[test]
fn a_font_whose_letters_were_only_counted_writes_none_of_them() {
    use andromeda_pdf::fonts::Font;
    let doc = page("");
    let font = |from: i32| {
        // c1, c2 and so on: the names say nothing, and code 48 need not be a zero.
        let mut names = vec![Obj::from(i64::from(from))];
        names.extend((from..60).map(|n| Obj::from(format!("c{n}").as_str())));
        let widths: Vec<Obj> = (from..60).map(|_| Obj::Int(500)).collect();
        let font = Dict::new().with("Type", "Font").with("Subtype", "Type1").with("BaseFont", "ABCDEF+T1163").with("FirstChar", i64::from(from))
            .with("Widths", widths).with("Encoding", Dict::new().with("Differences", names));
        Font::read(&doc, &font)
    };
    assert_eq!(font(1).encode("120"), None);
    // Codes that begin where letters do are most often what they look like.
    assert_eq!(font(33).encode("120"), Some(b"120".to_vec()));
}

#[test]
fn nepali_beside_an_old_font_is_written_in_that_font() {
    let mut doc = page("BT /F3 12 Tf 20 200 Td (g]kfn ;/sf/ ljefu ljj/0f) Tj ET");
    let at = doc.pages()[0];
    let (kind, line) = near(&doc, &at, 160.0, 98.0);
    assert_eq!((kind.font, line), (7, Some(100.0)));
    let before = letters::letters(&doc, &at).all.len();
    marks::add(&mut doc, 0, &New::Text((160.0, 100.0), "प्रतिवेदन २०८३ A", &kind), 0).unwrap();
    let all = letters::letters(&doc, &doc.pages()[0]);
    let codes: String = all.all[before..].iter().map(|l| all.says(l)).collect();
    assert_eq!(codes, "k|ltj]bg @)*# A", "the letter A comes from another font");
}
