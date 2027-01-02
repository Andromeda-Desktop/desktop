//! `andromeda-preview-helper thumbnail <size> <in> <out>`: the PDF thumbnailer entry point.

use std::process::Command;

/// A one-page A4 PDF.
fn pdf(dir: &std::path::Path) -> std::path::PathBuf {
    let path = dir.join("doc.pdf");
    let surface = cairo::PdfSurface::new(595.0, 842.0, &path).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(48.0);
    cr.move_to(72.0, 144.0);
    cr.show_text("Report").unwrap();
    cr.show_page().unwrap();
    drop(cr);
    surface.finish();
    path
}

fn run(size: &str, input: &std::path::Path, output: &std::path::Path) -> std::process::Output {
    Command::new(env!("CARGO_BIN_EXE_andromeda-preview-helper"))
        .args(["thumbnail", size])
        .arg(input)
        .arg(output)
        .output()
        .unwrap()
}

/// Width and height from a PNG's IHDR.
fn png_size(bytes: &[u8]) -> (u32, u32) {
    assert_eq!(&bytes[..8], b"\x89PNG\r\n\x1a\n", "not a PNG");
    let at = |i: usize| u32::from_be_bytes([bytes[i], bytes[i + 1], bytes[i + 2], bytes[i + 3]]);
    (at(16), at(20))
}

#[test]
fn first_page_fits_the_requested_box() {
    let dir = tempfile::tempdir().unwrap();
    let out = dir.path().join("out.png");
    let result = run("256", &pdf(dir.path()), &out);
    assert!(result.status.success(), "{}", String::from_utf8_lossy(&result.stderr));
    // A4 portrait: the height takes the box.
    assert_eq!(png_size(&std::fs::read(&out).unwrap()), (181, 256));
}

#[test]
fn an_existing_output_is_never_written_through() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("victim");
    std::fs::write(&target, b"keep").unwrap();
    let out = dir.path().join("out.png");
    std::os::unix::fs::symlink(&target, &out).unwrap();
    assert!(!run("256", &pdf(dir.path()), &out).status.success());
    assert_eq!(std::fs::read(&target).unwrap(), b"keep");
}

#[test]
fn a_file_that_is_not_a_pdf_gives_no_thumbnail() {
    let dir = tempfile::tempdir().unwrap();
    let input = dir.path().join("fake.pdf");
    std::fs::write(&input, b"%PDF-1.7 but nothing else").unwrap();
    let out = dir.path().join("out.png");
    assert!(!run("256", &input, &out).status.success());
}

/// A zip that compresses nothing.
fn zip(parts: &[(&str, &str)]) -> Vec<u8> {
    let crc = |bytes: &[u8]| {
        !bytes.iter().fold(u32::MAX, |crc, byte| {
            (0..8).fold(crc ^ u32::from(*byte), |crc, _| if crc & 1 == 1 { crc >> 1 ^ 0xEDB8_8320 } else { crc >> 1 })
        })
    };
    let (mut out, mut list) = (Vec::new(), Vec::new());
    for (name, text) in parts {
        let at = u32::try_from(out.len()).unwrap();
        let length = u32::try_from(text.len()).unwrap();
        let mut about = vec![20, 0, 0, 0, 0, 0, 0, 0, 0, 0];
        about.extend(crc(text.as_bytes()).to_le_bytes());
        about.extend(length.to_le_bytes());
        about.extend(length.to_le_bytes());
        about.extend(u16::try_from(name.len()).unwrap().to_le_bytes());
        about.extend([0, 0]);
        out.extend(b"PK\x03\x04");
        out.extend(&about);
        out.extend(name.as_bytes());
        out.extend(text.as_bytes());
        list.extend(b"PK\x01\x02\x14\x00");
        list.extend(&about);
        list.extend([0; 10]);
        list.extend(at.to_le_bytes());
        list.extend(name.as_bytes());
    }
    let (at, count) = (u32::try_from(out.len()).unwrap(), u16::try_from(parts.len()).unwrap().to_le_bytes());
    let length = u32::try_from(list.len()).unwrap();
    out.extend(list);
    out.extend(b"PK\x05\x06\0\0\0\0");
    out.extend(count);
    out.extend(count);
    out.extend(length.to_le_bytes());
    out.extend(at.to_le_bytes());
    out.extend([0, 0]);
    out
}

#[test]
fn a_word_file_shows_its_first_page() {
    const TYPES: &str = r#"<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>"#;
    const LINKS: &str = r#"<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>"#;
    const TEXT: &str = r#"<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:rPr><w:sz w:val="144"/></w:rPr><w:t>Report</w:t></w:r></w:p><w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="720" w:right="720" w:bottom="720" w:left="720" w:header="0" w:footer="0" w:gutter="0"/></w:sectPr></w:body></w:document>"#;
    let dir = tempfile::tempdir().unwrap();
    let make = |name: &str, body: &str| {
        let (input, out) = (dir.path().join(format!("{name}.docx")), dir.path().join(format!("{name}.png")));
        std::fs::write(&input, zip(&[("[Content_Types].xml", TYPES), ("_rels/.rels", LINKS), ("word/document.xml", body)])).unwrap();
        let result = Command::new(env!("CARGO_BIN_EXE_andromeda-preview-helper"))
            .args(["thumbnail-word", "256"])
            .arg(&input)
            .arg(&out)
            .output()
            .unwrap();
        assert!(result.status.success(), "{}", String::from_utf8_lossy(&result.stderr));
        std::fs::read(out).unwrap()
    };
    let written = make("written", TEXT);
    assert_eq!(png_size(&written), (181, 256));
    // The words are on it.
    assert_ne!(written, make("empty", &TEXT.replace("Report", "")));
}
