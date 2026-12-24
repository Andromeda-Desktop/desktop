#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::Reason;
use andromeda_setup::filter::RawFile;
use andromeda_setup::picture::clean;
use common::{all, all_bytes, built, chosen, chunk, holds, png, read, table};
use proptest::prelude::*;

/// Stands in every place a picture can tell where and when it was taken.
const PLACE: &str = "GPS 52.5200N 13.4050E serial 4711";

fn segment(code: u8, body: &[u8]) -> Vec<u8> {
    let length = u16::try_from(body.len() + 2).unwrap().to_be_bytes();
    [&[0xFF, code][..], &length, body].concat()
}

/// EXIF in little-endian order: a camera maker, the orientation and the place.
fn exif(orientation: u8) -> Vec<u8> {
    let mut body = b"Exif\0\0II*\0\x08\0\0\0\x02\0".to_vec();
    body.extend(b"\x0f\x01\x02\0\x04\0\0\0cam\0");
    body.extend([0x12, 0x01, 3, 0, 1, 0, 0, 0, orientation, 0, 0, 0]);
    body.extend([0; 4]);
    body.extend(PLACE.as_bytes());
    body
}

/// The JPEG of a phone, and what has to be left of it.
fn jpeg(orientation: u8) -> (Vec<u8>, Vec<u8>) {
    let place = PLACE.as_bytes();
    let start = vec![0xFF, 0xD8];
    let jfif = segment(0xE0, b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0");
    let icc = segment(0xE2, b"ICC_PROFILE\0\x01\x01colours");
    let adobe = segment(0xEE, b"Adobe\0d\0\0\0\0\x01");
    let tables = [segment(0xDB, &[1; 65]), segment(0xC0, &[8, 0, 1, 0, 1, 1, 1, 0x11, 0]), segment(0xC4, &[2; 20])];
    // Coded data with a stuffed byte and a restart marker, then a second scan as a progressive picture has.
    let scan = [segment(0xDA, &[1, 1, 0, 0, 63, 0]), vec![0x12, 0xFF, 0x00, 0x34, 0xFF, 0xD0, 0x56]].concat();
    let scans = [scan.clone(), segment(0xC4, &[3; 20]), scan].concat();
    let end = vec![0xFF, 0xD9];

    let mut dirty = [start.clone(), jfif.clone(), segment(0xE1, &exif(orientation))].concat();
    dirty.extend(segment(0xE1, &[b"http://ns.adobe.com/xap/1.0/\0".as_slice(), place].concat()));
    dirty.extend(icc.clone());
    dirty.extend(segment(0xE2, &[b"MPF\0".as_slice(), place].concat()));
    for code in (0xE3..=0xED).chain([0xEF, 0xFE]) {
        dirty.extend(segment(code, place));
    }
    dirty.extend([adobe.clone(), tables.concat(), scans.clone(), end.clone()].concat());
    // A motion photo's video and a second picture stand after the end.
    dirty.extend([place, &[0xFF, 0xD8], &segment(0xE1, place), &[0xFF, 0xD9]].concat());

    let turned = if (2..=8).contains(&orientation) {
        let mut body = b"Exif\0\0MM\0*\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0".to_vec();
        body.push(orientation);
        body.extend([0; 6]);
        segment(0xE1, &body)
    } else {
        Vec::new()
    };
    let kept = [start, jfif, turned, icc, adobe, tables.concat(), scans, end].concat();
    (dirty, kept)
}

/// Chunks that say how the picture looks or moves, and a critical one of a kind unknown here.
const LOOKS: &[&[u8; 4]] = &[
    b"cHRM", b"gAMA", b"iCCP", b"sBIT", b"sRGB", b"cICP", b"mDCV", b"cLLI", b"bKGD", b"hIST", b"tRNS", b"pHYs",
    b"sPLT", b"acTL", b"fcTL", b"fdAT", b"CgBI",
];

fn dirty_png() -> (Vec<u8>, Vec<u8>) {
    let plain = png("pixel data");
    let (head, rest) = plain.split_at(8 + 25);
    let mut dirty = head.to_vec();
    let mut kept = head.to_vec();
    // The named ones, and two that carry details under names no list of ours knows.
    for name in [b"eXIf", b"tEXt", b"zTXt", b"iTXt", b"tIME", b"caBX", b"vpAg"] {
        dirty.extend(chunk(*name, PLACE.as_bytes()));
    }
    for name in LOOKS {
        dirty.extend(chunk(**name, b"look"));
        kept.extend(chunk(**name, b"look"));
    }
    dirty.extend(rest);
    kept.extend(rest);
    dirty.extend(PLACE.as_bytes());
    (dirty, kept)
}

fn chunks(list: &[(&[u8; 4], &[u8])]) -> Vec<u8> {
    let mut out = Vec::new();
    for (name, data) in list {
        out.extend([&name[..], &u32::try_from(data.len()).unwrap().to_le_bytes(), data].concat());
        out.extend(vec![0; data.len() % 2]);
    }
    out
}

fn riff(list: &[(&[u8; 4], &[u8])]) -> Vec<u8> {
    let body = [b"WEBP".to_vec(), chunks(list)].concat();
    [b"RIFF".to_vec(), u32::try_from(body.len()).unwrap().to_le_bytes().to_vec(), body].concat()
}

/// An animation, with an unknown chunk at the top and one inside its frame.
fn animated_webp() -> (Vec<u8>, Vec<u8>) {
    let flags = [0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    let pictures: &[(&[u8; 4], &[u8])] = &[(b"ALPH", b"alpha"), (b"VP8 ", b"lossy"), (b"VP8L", b"pixel data!")];
    let place = PLACE.as_bytes();
    let frame = [vec![7; 16], chunks(pictures)].concat();
    let dirty_frame = [vec![7; 16], chunks(&[(b"UNKN", place)]), chunks(pictures)].concat();
    let dirty = riff(&[(b"VP8X", &flags), (b"ANIM", b"loops"), (b"ANMF", &dirty_frame), (b"JUNK", place)]);
    (dirty, riff(&[(b"VP8X", &flags), (b"ANIM", b"loops"), (b"ANMF", &frame)]))
}

fn webp() -> (Vec<u8>, Vec<u8>) {
    let (flags, clean_flags) = ([0x2C, 0, 0, 0, 0, 0, 0, 0, 0, 0], [0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
    let mut dirty = riff(&[
        (b"VP8X", &flags),
        (b"ICCP", b"colours"),
        (b"VP8L", b"pixel data!"),
        (b"EXIF", PLACE.as_bytes()),
        (b"XMP ", PLACE.as_bytes()),
    ]);
    dirty.extend(PLACE.as_bytes());
    (dirty, riff(&[(b"VP8X", &clean_flags), (b"ICCP", b"colours"), (b"VP8L", b"pixel data!")]))
}

fn blocks(data: &[u8]) -> Vec<u8> {
    let length = u8::try_from(data.len()).unwrap();
    [&[length][..], data, &[0]].concat()
}

fn gif() -> (Vec<u8>, Vec<u8>) {
    let head = b"GIF89a\x01\0\x01\0\x80\0\0\0\0\0\xff\xff\xff".to_vec();
    let looping = [b"\x21\xff\x0bNETSCAPE2.0".to_vec(), blocks(&[1, 0, 0])].concat();
    let comment = [b"\x21\xfe".to_vec(), blocks(PLACE.as_bytes())].concat();
    // XMP is written raw and closed by a trailer that ends any walk over it.
    let mut xmp = [b"\x21\xff\x0bXMP DataXMP".as_slice(), PLACE.as_bytes(), &[1]].concat();
    xmp.extend((0..=255).rev());
    xmp.push(0);
    let older = [b"\x21\xff\x0bANIMEXTS1.0".to_vec(), blocks(&[1, 0, 0])].concat();
    let private = [b"\x21\xff\x0bSOMEAPP 1.0".to_vec(), blocks(PLACE.as_bytes())].concat();
    let unknown = [b"\x21\x42".to_vec(), blocks(PLACE.as_bytes())].concat();
    let control = [b"\x21\xf9".to_vec(), blocks(&[0, 10, 0, 0])].concat();
    let words = [b"\x21\x01".to_vec(), blocks(b"shown words")].concat();
    let image = [b"\x2c\0\0\0\0\x01\0\x01\0\0\x02".to_vec(), blocks(b"\x4c\x01")].concat();
    let extensions = [&looping[..], &comment, &xmp, &private, &unknown, &older].concat();
    let dirty = [&head[..], &extensions, &control, &words, &image, b";", PLACE.as_bytes()].concat();
    (dirty, [&head[..], &looping, &older, &control, &words, &image, b";"].concat())
}

const SAMPLES: usize = 6;

fn samples() -> [(&'static str, Vec<u8>, Vec<u8>); SAMPLES] {
    [
        ("jpg", jpeg(6)),
        ("jpeg", jpeg(1)),
        ("png", dirty_png()),
        ("webp", webp()),
        ("webp", animated_webp()),
        ("gif", gif()),
    ]
    .map(|(extension, (dirty, kept))| (extension, dirty, kept))
}

#[test]
fn details_go_and_the_picture_stays() {
    for (extension, dirty, kept) in samples() {
        assert!(holds(&dirty, PLACE), "{extension}");
        let cleaned = clean(extension, &dirty).unwrap();
        assert_eq!(cleaned, kept, "{extension}");
        assert!(!holds(&cleaned, PLACE), "{extension}");
        assert_eq!(clean(extension, &cleaned).unwrap(), kept, "{extension}");
    }
    for orientation in 0..=9 {
        let (dirty, kept) = jpeg(orientation);
        assert_eq!(clean("jpg", &dirty).unwrap(), kept, "orientation {orientation}");
    }
    let bmp = b"BM\x1a\0\0\0\0\0\0\0\x1a\0\0\0pixel data".to_vec();
    assert_eq!(clean("bmp", &bmp).unwrap(), bmp);
    let svg = b"<?xml version='1.0'?><svg/>".to_vec();
    assert_eq!(clean("svg", &svg).unwrap(), svg);
}

#[test]
fn the_content_decides_and_not_the_name() {
    let (dirty, kept) = dirty_png();
    assert_eq!(clean("jpg", &dirty).unwrap(), kept);
    let (dirty, _) = jpeg(6);
    for (extension, bytes) in
        [("svg", dirty.as_slice()), ("png", b"<svg/>"), ("png", PLACE.as_bytes()), ("jpg", b""), ("webp", b"RIFF")]
    {
        assert_eq!(clean(extension, bytes), Err(Reason::Details), "{extension}");
    }
}

#[test]
fn a_picture_that_is_not_rewritten_passes_only_without_details() {
    let avif = [b"\0\0\0\x14ftypavif\0\0\0\0mif1".to_vec(), b"pixels".to_vec()].concat();
    let boxed = [b"\0\0\0\x0cJXL \r\n\x87\n".to_vec(), b"jxlcpixels".to_vec()].concat();
    let bare = b"\xff\x0apixels".to_vec();
    for (extension, plain) in [("avif", avif), ("jxl", boxed), ("jxl", bare)] {
        assert_eq!(clean(extension, &plain).unwrap(), plain, "{extension}");
        let marks = ["Exif", "http://ns.adobe.com/xap/1.0/", "http://ns.adobe.com/exif/1.0/", "brob", "xml "];
        for mark in marks.into_iter().chain(["jumb", "c2pa"]) {
            let detailed = [plain.as_slice(), mark.as_bytes()].concat();
            assert_eq!(clean(extension, &detailed), Err(Reason::Details), "{extension} with {mark}");
        }
    }
}

#[test]
fn every_cut_is_taken_or_refused() {
    for (extension, dirty, _) in samples() {
        for length in 0..dirty.len() {
            match clean(extension, &dirty[..length]) {
                Ok(cleaned) => assert!(!holds(&cleaned, PLACE), "{extension} cut at {length}"),
                Err(reason) => assert_eq!(reason, Reason::Details),
            }
        }
    }
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 512, failure_persistence: None, ..ProptestConfig::default() })]

    #[test]
    fn edited_bytes_are_taken_or_refused(
        pick in 0..SAMPLES,
        edits in prop::collection::vec((any::<prop::sample::Index>(), any::<u8>()), 1..12),
    ) {
        let (extension, mut bytes, _) = samples()[pick].clone();
        for (at, value) in edits {
            let at = at.index(bytes.len());
            bytes[at] = value;
        }
        if let Err(reason) = clean(extension, &bytes) {
            prop_assert_eq!(reason, Reason::Details);
        }
    }
}

#[test]
fn neither_a_wallpaper_nor_a_theme_picture_carries_its_details_out() {
    let dir = tempfile::tempdir().unwrap();
    let home = dir.path().join("home");
    std::fs::create_dir(&home).unwrap();
    let (photo, kept_photo) = jpeg(6);
    let (icon, kept_icon) = dirty_png();
    std::fs::write(home.join("photo.jpg"), &photo).unwrap();
    std::fs::write(home.join("raw.avif"), "\0\0\0\x14ftypavif\0\0\0\0mif1Exif").unwrap();
    let shell = table("[wallpaper]\ndefault = { path = '~/photo.jpg' }\nfavorite = ['~/raw.avif']");
    let mut inputs = chosen(&[("shell", shell)]);
    let file = |name: &str, bytes: &[u8]| RawFile { name: name.to_owned(), bytes: bytes.to_vec() };
    inputs.files = vec![
        file("files/data/themes/one/icon.PNG", &icon),
        file("files/data/themes/one/no-extension", &photo),
        file("files/data/themes/one/broken.png", PLACE.as_bytes()),
    ];
    let (setup, left) = built(&home, &inputs, all());
    let report: Vec<(&str, Reason)> = left.iter().map(|item| (item.path.as_str(), item.reason)).collect();
    assert_eq!(
        report,
        [("files/data/themes/one/broken.png", Reason::Details), ("wallpaper.favorite[0]", Reason::Details)]
    );
    assert_eq!(setup.files.len(), 3);
    let bytes = all_bytes(&setup, dir.path());
    assert!(!holds(&bytes, PLACE));
    for kept in [&kept_photo, &kept_icon] {
        assert!(bytes.windows(kept.len()).any(|window| window == kept), "the picture was not carried whole");
    }
    let image = setup.files.keys().find(|name| name.starts_with("images/")).unwrap();
    assert_eq!(std::path::Path::new(image).extension(), Some("jpg".as_ref()));
    let back = read(&dir.path().join("out.andromeda-setup")).unwrap();
    assert_eq!(back.files[image].size, kept_photo.len() as u64);
}
