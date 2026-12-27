//! What a photo or a scan of a sheet needs, and what it must not lose.

use andromeda_pdf::scan::{Photo, Way, look, make};

/// Dark marks like the words of lines, on paper: places from 0 to 1 both ways.
fn written(u: f64, v: f64) -> bool {
    let line = ((v - 0.1) / 0.03).floor();
    let (along, down) = (u - 0.1, (v - 0.1).rem_euclid(0.03));
    let long = 0.8 - (line * 0.37).rem_euclid(1.0) * 0.3;
    (0.0..0.75).contains(&(v - 0.1)) && (0.0..long).contains(&along) && down < 0.012 && (along + line * 0.013).rem_euclid(0.02) < 0.014
}

fn picture(w: usize, h: usize, at: impl Fn(f64, f64) -> u8) -> Vec<u8> {
    (0..w * h).flat_map(|i| [at((i % w) as f64 + 0.5, (i / w) as f64 + 0.5); 3]).collect()
}

/// A sheet, lit from the left, on a dark table; `lean` in degrees.
fn photo(w: usize, h: usize, lean: f64) -> Vec<u8> {
    let (sin, cos) = lean.to_radians().sin_cos();
    let (sw, sh) = (w as f64 * 0.75, h as f64 * 0.75);
    picture(w, h, |x, y| {
        let (dx, dy) = (x - w as f64 / 2.0, y - h as f64 / 2.0);
        let (u, v) = ((dx * cos + dy * sin) / sw + 0.5, (dy * cos - dx * sin) / sh + 0.5);
        if !(0.0..1.0).contains(&u) || !(0.0..1.0).contains(&v) {
            40 + ((x as usize * 7 + y as usize * 13) % 11) as u8
        } else if written(u, v) {
            35
        } else {
            (225.0 - 60.0 * u) as u8
        }
    })
}

#[test]
fn a_sheet_is_cut_out_and_cleaning_it_again_changes_nothing() {
    let (w, h) = (900, 1200);
    let rgb = photo(w, h, 3.0);
    let seen = look(&Photo { width: w, height: h, rgb: &rgb });
    let sheet = seen.sheet.expect("there is a sheet");
    let (sin, cos) = 3.0_f64.to_radians().sin_cos();
    for (corner, (u, v)) in sheet.iter().zip([(-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)]) {
        let (x, y) = (u * 675.0, v * 900.0);
        let right = (x * cos - y * sin + 450.0, x * sin + y * cos + 600.0);
        assert!((corner.0 - right.0).hypot(corner.1 - right.1) < 4.0, "{corner:?} {right:?}");
    }
    assert!(seen.paper);
    let page = make(&Photo { width: w, height: h, rgb: &rgb }, &seen, 4000);
    assert!(page.gray && page.pixels.len() == page.width * page.height);
    // So near to letter paper that it is taken for it.
    assert!((page.width as f64 / page.height as f64 - 8.5 / 11.0).abs() < 0.01, "{} x {}", page.width, page.height);
    // White paper up to every edge, and the words are still there.
    let white = page.pixels.iter().filter(|&&v| v > 245).count() * 100 / page.pixels.len();
    assert!((60..95).contains(&white), "{white}");
    for (x, y) in [(2, 2), (page.width - 3, 2), (page.width - 3, page.height - 3), (2, page.height - 3)] {
        assert!(page.pixels[y * page.width + x] > 245, "the table shows at {x}, {y}");
    }
    let rgb: Vec<u8> = page.pixels.iter().flat_map(|&v| [v; 3]).collect();
    let again = look(&Photo { width: page.width, height: page.height, rgb: &rgb });
    assert!(again.nothing(), "{again:?}");
}

#[test]
fn a_white_field_beside_a_picture_is_not_the_sheet() {
    let (w, h) = (1200, 850);
    // The left half is paper with words, the right half a dark picture that goes up to the edges.
    let rgb = picture(w, h, |x, y| {
        let u = x / 560.0;
        if u < 1.0 {
            if written(u, y / h as f64) { 30 } else { 255 }
        } else {
            (60.0 + (x / 40.0).sin() * 20.0 + (y / 30.0).cos() * 20.0) as u8
        }
    });
    assert!(look(&Photo { width: w, height: h, rgb: &rgb }).sheet.is_none());
    // A white panel in the middle of a dark page, as straight as only print is.
    let rgb = picture(w, h, |x, y| {
        let (u, v) = ((x - 150.0) / 900.0, (y - 100.0) / 650.0);
        if (0.0..1.0).contains(&u) && (0.0..1.0).contains(&v) { if written(u, v) { 30 } else { 250 } } else { 70 }
    });
    assert!(look(&Photo { width: w, height: h, rgb: &rgb }).sheet.is_none());
}

#[test]
fn a_place_in_the_photo_is_found_on_the_page() {
    let (w, h) = (900, 1200);
    let rgb = photo(w, h, -4.0);
    let mut seen = look(&Photo { width: w, height: h, rgb: &rgb });
    assert!(seen.sheet.is_some());
    seen.lean = 1.5;
    for turns in 0..4 {
        seen.turns = turns;
        let way = Way::new((w, h), &seen, 4000);
        // The middle of the sheet stays the middle of the page, and its first corner goes where the turns take it.
        let (x, y) = way.onto(450.0, 600.0);
        let (fw, fh) = (way.width as f64, way.height as f64);
        assert!((x / fw - 0.5).abs() < 0.01 && (y / fh - 0.5).abs() < 0.01, "{turns}: {x} {y}");
        let first = seen.sheet.unwrap_or_default()[0];
        let (x, y) = way.onto(first.0, first.1);
        let near = |a: f64, b: f64| (a - b).abs() < 0.05;
        let right = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)][usize::from(turns)];
        assert!(near(x / fw, right.0) && near(y / fh, right.1), "{turns}: {x} {y} of {fw} {fh}");
    }
}
