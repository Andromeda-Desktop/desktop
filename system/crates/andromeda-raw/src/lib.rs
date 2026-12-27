//! Develops a camera's raw file so that it looks like the picture the camera itself keeps in it, and still holds the light
//! that picture has lost.

pub mod align;
pub mod calm;
pub mod libraw;
pub mod look;
pub mod picture;

use align::Way;
use anyhow::{Result, ensure};
use calm::Rooted;
use look::Look;
use picture::{Picture, by_rows, fitted};

/// The camera's own picture, upright and as sRGB, at most `SAMPLE` pixels on its longer side, and its full size.
pub struct Camera {
    pub full: (usize, usize),
    pub picture: Picture,
}
pub const SAMPLE: usize = 1600;
/// For the colours less is enough.
const COLOURS: usize = 1000;
/// Farther from the camera's picture than this it is another scene, or a broken file.
const OFF: f32 = 0.1;

/// Two pictures of one size, 8 bits a value and red, green, blue, 255 a pixel. `shown` is the photo; `beyond` holds the
/// same values on a scale that reaches past white and is fine in the dark (`far`).
pub struct Photo {
    pub width: usize,
    pub height: usize,
    pub shown: Vec<[u8; 4]>,
    pub beyond: Vec<[u8; 4]>,
}

/// The scale of `Photo::beyond`: 0 to 4, where 1 is white. `photo_edit.cpp` has its inverse.
pub fn far(v: f32) -> f32 {
    (1.0 + 64.0 * v.clamp(0.0, 4.0)).log2() / 8.005_625
}

pub fn develop(raw: &Rooted, camera: Option<&Camera>) -> Result<Photo> {
    let small = |longest| {
        Picture::shrunk(raw.width, raw.height, fitted(raw.width, raw.height, longest), |x, y| raw.linear(x, y))
    };
    let Some(camera) = camera else {
        let look = Look::plain(&small(COLOURS));
        return Ok(painted(raw, (raw.width, raw.height), &Place::Shift(0, 0), &look));
    };
    let (fw, fh) = camera.full;
    ensure!(fw > 0 && fh > 0 && camera.picture.rgb.len() == camera.picture.width * camera.picture.height, "no picture");
    let turned = (fw > fh) != (raw.width > raw.height) && fw.abs_diff(fh) > fw / 20;
    ensure!(!turned, "the camera's picture stands another way");
    let whole = fw.max(fh) * 10 >= raw.width.max(raw.height) * 9;
    let pitch = if whole { 1.0 } else { (raw.width as f64 / fw as f64).min(raw.height as f64 / fh as f64) };
    let sample = small(SAMPLE);
    let per_pixel = pitch * (fw as f64 / camera.picture.width as f64) * (sample.width as f64 / raw.width as f64);
    let Some(way) = align::way(&camera.picture, &sample, per_pixel) else { anyhow::bail!("two different pictures") };
    let size = if whole {
        (fw, fh)
    } else {
        let to = |v: usize| (v as f64 * pitch * way.scale).round().max(1.0) as usize;
        (to(fw), to(fh))
    };
    let place = Place::of(&way, size, (fw as f64).hypot(fh as f64) / 2.0 * pitch, (raw.width, raw.height));

    let few = small(COLOURS);
    let shown = camera.picture.within(COLOURS);
    let step = size.0 as f64 / shown.width as f64;
    let mut there = Picture { width: shown.width, height: shown.height, rgb: vec![[0.0; 3]; shown.rgb.len()] };
    let to = few.width as f64 / raw.width as f64;
    by_rows(&mut there.rgb, shown.width, |y, row| {
        for (x, out) in row.iter_mut().enumerate() {
            let (rx, ry) = place.on_raw((x as f64 + 0.5) * step - 0.5, (y as f64 + 0.5) * step - 0.5);
            *out = few.between(((rx + 0.5) * to - 0.5) as f32, ((ry + 0.5) * to - 0.5) as f32);
        }
    });
    let Some(look) = Look::learned(&there, &shown) else { anyhow::bail!("nothing to learn from") };
    let off = look.off(&there, &shown);
    log::debug!("{place:?}, {:.1} of 255 from the camera's", off * 255.0);
    ensure!(off < OFF, "too far from the camera's picture: {off}");
    Ok(painted(raw, size, &place, &look))
}

/// Where a pixel of the photo lies on the raw one.
#[derive(Debug)]
enum Place {
    Shift(i64, i64),
    Bent { way: Way, half: f64, unit: f64, size: (usize, usize), raw: (usize, usize) },
}

impl Place {
    /// `unit`: raw pixels for one of the way's.
    fn of(way: &Way, size: (usize, usize), unit: f64, raw: (usize, usize)) -> Self {
        let half = (size.0 as f64).hypot(size.1 as f64) / 2.0;
        let bent = Self::Bent { way: *way, half, unit, size, raw };
        // Almost only moved: the pixels stay as sharp as they are.
        let mut low = (f64::MAX, f64::MAX);
        let mut high = (f64::MIN, f64::MIN);
        for j in 0..=8 {
            for i in 0..=8 {
                let (x, y) = ((size.0 - 1) as f64 * f64::from(i) / 8.0, (size.1 - 1) as f64 * f64::from(j) / 8.0);
                let (rx, ry) = bent.on_raw(x, y);
                low = (low.0.min(rx - x), low.1.min(ry - y));
                high = (high.0.max(rx - x), high.1.max(ry - y));
            }
        }
        if high.0 - low.0 < 2.0 && high.1 - low.1 < 2.0 {
            return Self::Shift((low.0.midpoint(high.0)).round() as i64, (low.1.midpoint(high.1)).round() as i64);
        }
        bent
    }
    fn on_raw(&self, x: f64, y: f64) -> (f64, f64) {
        match *self {
            Self::Shift(dx, dy) => (x + dx as f64, y + dy as f64),
            Self::Bent { way, half, unit, size, raw } => {
                let (u, v) = way.go((x - (size.0 as f64 - 1.0) / 2.0) / half, (y - (size.1 as f64 - 1.0) / 2.0) / half);
                (u * unit + (raw.0 as f64 - 1.0) / 2.0, v * unit + (raw.1 as f64 - 1.0) / 2.0)
            }
        }
    }
}

/// In the square root of light, as it is stored. Catmull-Rom, kept within what its four nearest pixels hold, so nothing glows around a light.
fn between(raw: &Rooted, x: f64, y: f64) -> [f32; 3] {
    let weights = |t: f32| {
        let (t2, t3) = (t * t, t * t * t);
        [-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0, -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2]
    };
    let (fx, fy) = (x.floor(), y.floor());
    let (wx, wy) = (weights((x - fx) as f32), weights((y - fy) as f32));
    let side = |v: f64, i: usize, n: usize| (v as i64 + i as i64 - 1).clamp(0, n as i64 - 1) as usize;
    let mut sum = [0.0_f32; 3];
    let (mut low, mut high) = ([f32::MAX; 3], [0.0_f32; 3]);
    for (j, wy) in wy.iter().enumerate() {
        let row = side(fy, j, raw.height) * raw.width;
        for (i, wx) in wx.iter().enumerate() {
            let there = raw.rgb[row + side(fx, i, raw.width)];
            for c in 0..3 {
                let v = f32::from(there[c]);
                sum[c] += wx * wy * v;
                if (1..3).contains(&i) && (1..3).contains(&j) {
                    low[c] = low[c].min(v);
                    high[c] = high[c].max(v);
                }
            }
        }
    }
    std::array::from_fn(|c| sum[c].clamp(low[c], high[c]))
}

fn painted(raw: &Rooted, size: (usize, usize), place: &Place, look: &Look) -> Photo {
    let mut both = vec![([0_u8; 4], [0_u8; 4]); size.0 * size.1];
    by_rows(&mut both, size.0, |y, row| {
        for (x, out) in row.iter_mut().enumerate() {
            let light = match place {
                Place::Shift(dx, dy) => {
                    let side = |v: usize, by: i64, n: usize| (v as i64 + by).clamp(0, n as i64 - 1) as usize;
                    raw.rgb[side(y, *dy, raw.height) * raw.width + side(x, *dx, raw.width)].map(f32::from)
                }
                Place::Bent { .. } => {
                    let (rx, ry) = place.on_raw(x as f64, y as f64);
                    between(raw, rx, ry)
                }
            };
            let v = look.of(light, (x as f32 + 0.5) / size.0 as f32, (y as f32 + 0.5) / size.1 as f32);
            // Half a step of grain hides the steps themselves.
            let grain = (52.982_918 * (0.067_110_56 * x as f32 + 0.005_837_15 * y as f32).fract()).fract();
            let byte = |v: f32| (v.clamp(0.0, 1.0) * 255.0 + grain) as u8;
            *out =
                ([byte(v[0]), byte(v[1]), byte(v[2]), 255], [byte(far(v[0])), byte(far(v[1])), byte(far(v[2])), 255]);
        }
    });
    let (shown, beyond) = both.into_iter().unzip();
    Photo { width: size.0, height: size.1, shown, beyond }
}
