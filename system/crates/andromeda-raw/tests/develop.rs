//! The whole way from sensor light to the photo, with a camera made up here: it cuts a border off, bends the picture as a
//! lens correction does, has a look of its own and loses everything past white.

use andromeda_raw::align;
use andromeda_raw::calm::{Rooted, calm};
use andromeda_raw::picture::{Picture, fitted};
use andromeda_raw::{Camera, Photo, SAMPLE, develop, far};

const RAW: (usize, usize) = (1500, 1000);
const SHOWN: (usize, usize) = (1480, 984);

/// Light at a place: hills, a sky that is lighter than any screen, and small things to find.
fn light(x: f64, y: f64) -> [f64; 3] {
    let wave = |a: f64, b: f64| (x * a + (y * b).sin() * 3.0).sin() * (y * a * 0.7 + (x * b).cos() * 2.0).cos();
    let detail = 0.55 + 0.25 * wave(0.031, 0.017) + 0.2 * wave(0.11, 0.05);
    let sky = if y < 250.0 { 6.0 } else { 0.5 };
    let hue = 0.15 * wave(0.012, 0.01);
    [0.16 + hue, 0.17, 0.2 - hue].map(|c| c * detail * sky)
}
fn rooted(v: f64) -> u16 {
    ((v / 1.3).clamp(0.0, 1.0).sqrt() * 65535.0) as u16
}
fn raw() -> Rooted {
    let rgb = (0..RAW.0 * RAW.1).map(|i| light((i % RAW.0) as f64, (i / RAW.0) as f64).map(rooted)).collect();
    Rooted { width: RAW.0, height: RAW.1, rgb }
}
/// The camera's look: more contrast, warmer, and white from 1 on.
fn look([r, g, b]: [f64; 3]) -> [f64; 3] {
    let tone = |v: f64| {
        let s = v.max(0.0).powf(1.0 / 2.2);
        s + 0.3 * (s * s * (3.0 - 2.0 * s.min(1.0)) - s)
    };
    [tone(r * 1.08 + 0.02 * g), tone(g), tone(b * 0.93)]
}
fn on_raw(x: f64, y: f64, bent: bool) -> (f64, f64) {
    let (u, v) = (x - (SHOWN.0 as f64 - 1.0) / 2.0, y - (SHOWN.1 as f64 - 1.0) / 2.0);
    let r = u.hypot(v) / ((SHOWN.0 as f64).hypot(SHOWN.1 as f64) / 2.0);
    let s = if bent { 1.0 - 0.03 * r * r } else { 1.0 };
    (u * s + (RAW.0 as f64 - 1.0) / 2.0 - 3.0, v * s + (RAW.1 as f64 - 1.0) / 2.0 + 2.0)
}
fn camera(bent: bool) -> Camera {
    let whole = |x: usize, y: usize| {
        let (rx, ry) = on_raw(x as f64, y as f64, bent);
        look(light(rx, ry)).map(|v| ((v.min(1.0) * 255.0).round() / 255.0) as f32)
    };
    Camera { full: SHOWN, picture: Picture::shrunk(SHOWN.0, SHOWN.1, fitted(SHOWN.0, SHOWN.1, SAMPLE), whole) }
}
/// The value `beyond` stands for.
fn value(byte: u8) -> f64 {
    ((f64::from(byte) / 255.0 * 8.005_625).exp2() - 1.0) / 64.0
}
fn off(photo: &Photo, bent: bool) -> (f64, f64) {
    let (mut shown, mut past, mut whites) = (0.0, 0.0, 0.0);
    let mut count = 0.0;
    for y in (20..photo.height - 20).step_by(7) {
        for x in (20..photo.width - 20).step_by(7) {
            let (rx, ry) = on_raw(x as f64, y as f64, bent);
            let should = look(light(rx, ry));
            let at = y * photo.width + x;
            for c in 0..3 {
                shown += (f64::from(photo.shown[at][c]) / 255.0 - should[c].min(1.0)).abs();
                count += 1.0;
                if should[c] > 1.1 {
                    past += f64::from(u8::from(value(photo.beyond[at][c]) > 1.03));
                    whites += 1.0;
                }
            }
        }
    }
    (shown / count * 255.0, past / f64::max(whites, 1.0))
}

#[test]
fn looks_like_the_camera_and_keeps_what_is_past_white() {
    for bent in [false, true] {
        let photo = develop(&raw(), Some(&camera(bent))).unwrap();
        assert_eq!((photo.width, photo.height), SHOWN);
        let (shown, past) = off(&photo, bent);
        assert!(shown < 2.5, "{shown:.2} of 255 from the camera's look, bent {bent}");
        assert!(past > 0.9, "{past:.2} of the white places still have their light, bent {bent}");
    }
}

#[test]
fn finds_a_small_picture_and_gives_the_full_size() {
    let mut camera = camera(false);
    camera.picture = camera.picture.within(740);
    camera.full = (740, 492);
    let photo = develop(&raw(), Some(&camera)).unwrap();
    assert!(
        photo.width.abs_diff(SHOWN.0) <= 6 && photo.height.abs_diff(SHOWN.1) <= 6,
        "{} x {}",
        photo.width,
        photo.height
    );
}

#[test]
fn another_picture_is_refused() {
    let mut camera = camera(false);
    camera.picture.rgb.reverse();
    assert!(develop(&raw(), Some(&camera)).is_err());
    camera.picture.rgb.fill([0.5; 3]);
    assert!(develop(&raw(), Some(&camera)).is_err());
    camera.full = (984, 1480);
    assert!(develop(&raw(), Some(&camera)).is_err());
}

#[test]
fn without_a_picture_of_the_cameras_it_is_still_a_photo() {
    let photo = develop(&raw(), None).unwrap();
    assert_eq!((photo.width, photo.height), RAW);
    let mean = photo.shown.iter().map(|p| u64::from(p[1])).sum::<u64>() / photo.shown.len() as u64;
    assert!((60..200).contains(&mean), "{mean}");
}

#[test]
fn tiny_and_plain_pictures_do_not_stop_it() {
    for (w, h) in [(1, 1), (3, 40), (40, 3), (64, 64)] {
        let raw = Rooted { width: w, height: h, rgb: vec![[30000; 3]; w * h] };
        assert_eq!(develop(&raw, None).unwrap().shown.len(), w * h);
        let picture = Picture { width: w, height: h, rgb: vec![[0.5; 3]; w * h] };
        let _ = develop(&raw, Some(&Camera { full: (w, h), picture }));
    }
}

#[test]
fn a_way_leads_through_the_middle() {
    let way = align::Way { scale: 1.0, bend: [0.0; 2], shift: [0.1, 0.0] };
    assert_eq!(way.go(0.0, 0.0), (0.1, 0.0));
}

#[test]
fn the_scale_reaches_past_white() {
    for v in [0.0_f32, 0.01, 0.2, 1.0, 2.0, 4.0] {
        let byte = (far(v) * 255.0).round() as u8;
        assert!((value(byte) - f64::from(v)).abs() < 0.0005 + f64::from(v) * 0.025, "{v}");
    }
}

#[test]
fn coloured_grain_goes_and_light_stays() {
    let mut seed = 7_u32;
    let mut noise = || {
        seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        f64::from(seed >> 16) / 65535.0 - 0.5
    };
    let clean = |x: usize| if x < 200 { [12000.0, 14000.0, 20000.0] } else { [30000.0, 22000.0, 12000.0] };
    let (w, h) = (400, 200);
    let mut rgb: Vec<[u16; 3]> = (0..w * h).map(|i| clean(i % w).map(|v| (v + 5000.0 * noise()) as u16)).collect();
    // One pixel of the sensor that always shines.
    rgb[100 * w + 100] = [60000, 14000, 20000];
    let before = rgb.clone();
    let mut photo = Rooted { width: w, height: h, rgb };
    calm(&mut photo);
    let red = |p: &[u16; 3]| f64::from(p[0]) - f64::from(p[1]);
    let spread = |of: &[[u16; 3]]| {
        (0..of.len()).filter(|i| i % w < 190).map(|i| (red(&of[i]) + 2000.0).powi(2)).sum::<f64>() / (190 * h) as f64
    };
    assert!(spread(&photo.rgb) < spread(&before) / 4.0, "{} {}", spread(&photo.rgb), spread(&before));
    assert!(photo.rgb[100 * w + 100][0] < 25000, "the shining pixel");
    let light = |p: &[u16; 3]| (i64::from(p[0]) + 2 * i64::from(p[1]) + i64::from(p[2])) / 4;
    assert!(
        photo
            .rgb
            .iter()
            .zip(&before)
            .enumerate()
            .all(|(i, (a, b))| i == 100 * w + 100 || (light(a) - light(b)).abs() <= 8)
    );
    // The edge between the two colours stands where it stood.
    let mean = |x: usize| (0..h).map(|y| red(&photo.rgb[y * w + x])).sum::<f64>() / h as f64;
    assert!(mean(197) < 0.0 && mean(202) > 6000.0, "{} {}", mean(197), mean(202));
}
