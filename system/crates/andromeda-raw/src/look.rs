//! The camera's look, learned from its own picture: a tone curve, then what each colour turned into, then what was made
//! lighter or darker in one place alone. With it the developed photo looks like the one the camera showed, and goes on
//! past white where the camera's picture ends.

use crate::picture::{Picture, by_rows};

const DARK: f32 = 1.0 / 4096.0;
const LOW: f32 = -12.0; // the curve runs from here to HIGH, in stops
const HIGH: f32 = 0.6;
const BINS: usize = 96;
const WHITE: f32 = 0.97; // of the camera's picture: past it only "at least this" is known
const SIDE: usize = 25; // of the cube of colours
const TOP: f32 = 1.6; // the lightest value of the cube
const PLACES: [usize; 3] = [16, 11, 6]; // across, down, dark to light
const LIFT: f32 = 0.02;

pub struct Look {
    curve: Vec<f32>, // by the square root of the light, 0 to 65535
    cube: Vec<[f32; 3]>,
    places: Vec<f32>, // stops
}

fn rooted(linear: f32) -> f32 {
    linear.max(0.0).sqrt() * 65535.0
}

fn smooth(v: &mut Vec<f32>) {
    let at = |i: isize| v[i.clamp(0, v.len() as isize - 1) as usize];
    *v = (0..v.len() as isize)
        .map(|i| 0.1 * (at(i - 2) + at(i + 2)) + 0.2 * (at(i - 1) + at(i + 1)) + 0.4 * at(i))
        .collect();
}

/// What the camera's picture shows for each step of light: the middle one of all the values seen there.
fn tones(raw: &Picture, camera: &Picture) -> Vec<f32> {
    const LEVELS: usize = 256;
    let mut seen = vec![[0_u32; LEVELS]; BINS];
    for (a, j) in raw.rgb.iter().zip(&camera.rgb) {
        for c in 0..3 {
            let at = (((a[c] + DARK).log2() - LOW) / (HIGH - LOW) * BINS as f32).clamp(0.0, BINS as f32 - 1.0);
            seen[at as usize][(j[c] * 255.0 + 0.5) as usize % LEVELS] += 1;
        }
    }
    let least = (raw.rgb.len() / 4000).max(20) as u32;
    let mut known: Vec<(usize, f32)> = vec![];
    for (bin, counts) in seen.iter().enumerate() {
        let all: u32 = counts.iter().sum();
        if all < least {
            continue;
        }
        let mut sum = 0;
        let level = counts.iter().position(|&n| {
            sum += n;
            sum * 2 > all
        });
        known.push((bin, level.unwrap_or(0) as f32 / 255.0));
    }
    let (Some(&first), Some(&last)) = (known.first(), known.last()) else { return vec![] };
    let mut out: Vec<f32> = (0..BINS)
        .map(|i| {
            let next = known.partition_point(|k| k.0 < i);
            match (next.checked_sub(1).map(|p| known[p]), known.get(next)) {
                (_, Some(k)) if k.0 == i => k.1,
                (Some(a), Some(b)) => a.1 + (b.1 - a.1) * (i - a.0) as f32 / (b.0 - a.0) as f32,
                (None, _) => first.1 * 2_f32.powf((i as f32 - first.0 as f32) * (HIGH - LOW) / BINS as f32), // on to black
                (_, None) => last.1,
            }
        })
        .collect();
    for i in 1..BINS {
        out[i] = out[i].max(out[i - 1]);
    }
    (0..3).for_each(|_| smooth(&mut out));
    // Past white it goes on as light does on a screen: a stop more is 1.37 times the value.
    let end = out.iter().position(|&v| v >= 0.955).unwrap_or(last.0);
    let (from, step) = (out[end], (HIGH - LOW) / BINS as f32);
    for (i, v) in out.iter_mut().enumerate().skip(end) {
        *v = from * 2_f32.powf((i - end) as f32 * step / 2.2);
    }
    out
}

/// The eight corners around `at` on a grid, with their shares.
fn corners(at: [f32; 3], sides: [usize; 3]) -> [(usize, f32); 8] {
    let low: [usize; 3] = std::array::from_fn(|i| (at[i].max(0.0) as usize).min(sides[i] - 2));
    let part: [f32; 3] = std::array::from_fn(|i| (at[i] - low[i] as f32).clamp(0.0, 1.0));
    std::array::from_fn(|q| {
        let up: [usize; 3] = std::array::from_fn(|i| (q >> i) & 1);
        let share = (0..3).map(|i| if up[i] == 1 { part[i] } else { 1.0 - part[i] }).product();
        (((low[0] + up[0]) * sides[1] + low[1] + up[1]) * sides[2] + low[2] + up[2], share)
    })
}

/// A grid that is near `sum` / `weight` where much was seen, and near its neighbours where little was.
fn spread<const N: usize>(
    sum: &[[f64; N]],
    weight: &[f64],
    sides: [usize; 3],
    stiff: f64,
    still: f64,
) -> Vec<[f32; N]> {
    let mut v = vec![[0.0_f64; N]; sum.len()];
    let steps = [sides[1] * sides[2], sides[2], 1];
    for _ in 0..300 {
        for i in 0..v.len() {
            let place = [i / steps[0], i / steps[1] % sides[1], i % sides[2]];
            let (mut around, mut count) = ([0.0; N], 0.0);
            for axis in 0..3 {
                let mut add = |j: usize| {
                    (0..N).for_each(|c| around[c] += v[j][c]);
                    count += 1.0;
                };
                if place[axis] > 0 {
                    add(i - steps[axis]);
                }
                if place[axis] + 1 < sides[axis] {
                    add(i + steps[axis]);
                }
            }
            let all = weight[i] + stiff * count + still;
            v[i] = std::array::from_fn(|c| (sum[i][c] + stiff * around[c]) / all);
        }
    }
    v.into_iter().map(|v| v.map(|v| v as f32)).collect()
}

/// How much a pixel counts: an edge that lies a little off says nothing about colours.
fn trust(p: &Picture, x: usize, y: usize) -> f32 {
    let grey = |x: usize, y: usize| p.at(x, y).iter().sum::<f32>() / 3.0;
    let (l, r) = (grey(x.saturating_sub(1), y), grey((x + 1).min(p.width - 1), y));
    let (t, b) = (grey(x, y.saturating_sub(1)), grey(x, (y + 1).min(p.height - 1)));
    1.0 / (1.0 + ((r - l).hypot(b - t) / 0.04).powi(2))
}

impl Look {
    /// `raw` in linear light and `camera` in its own, of one size, lying on each other.
    pub fn learned(raw: &Picture, camera: &Picture) -> Option<Self> {
        let bins = tones(raw, camera);
        if bins.is_empty() {
            return None;
        }
        let curve: Vec<f32> = (0..=usize::from(u16::MAX))
            .map(|v| {
                let at = (((v as f32 / 65535.0).powi(2) + DARK).log2() - LOW) / (HIGH - LOW) * BINS as f32 - 0.5;
                let low = (at.max(0.0) as usize).min(BINS - 2);
                bins[low] + (bins[low + 1] - bins[low]) * (at - low as f32).clamp(0.0, 1.0)
            })
            .collect();
        let mut look =
            Self { curve, cube: vec![[0.0; 3]; SIDE * SIDE * SIDE], places: vec![0.0; PLACES.iter().product()] };
        let toned: Vec<[f32; 3]> = raw.rgb.iter().map(|c| c.map(|v| look.tone(rooted(v)))).collect();
        let trusted: Vec<f32> = (0..toned.len()).map(|i| trust(camera, i % camera.width, i / camera.width)).collect();
        // Only as far as the camera's picture tells: something past white may be anywhere past it.
        let missing = |c: usize, now: &[f32; 3], wanted: &[f32; 3]| {
            if wanted[c] >= WHITE { (wanted[c] - now[c]).max(0.0) } else { wanted[c] - now[c] }
        };

        let mut sum = vec![[0.0; 3]; look.cube.len()];
        let mut weight = vec![0.0; look.cube.len()];
        for ((now, wanted), &t) in toned.iter().zip(&camera.rgb).zip(&trusted) {
            for (i, share) in corners(now.map(|v| v / TOP * (SIDE - 1) as f32), [SIDE; 3]) {
                weight[i] += f64::from(share * t);
                (0..3).for_each(|c| sum[i][c] += f64::from(share * t * missing(c, now, wanted)));
            }
        }
        let much = toned.len() as f64 / 2e5;
        look.cube = spread(&sum, &weight, [SIDE; 3], much * 20.0, much * 0.02);

        let mut sum = vec![[0.0; 1]; look.places.len()];
        let mut weight = vec![0.0; look.places.len()];
        let mean = |c: &[f32; 3]| c.iter().sum::<f32>() / 3.0;
        for (at, ((now, wanted), &t)) in toned.iter().zip(&camera.rgb).zip(&trusted).enumerate() {
            let now = look.coloured(*now);
            let (is, should) = (mean(&now).max(0.0), mean(wanted));
            if should < 0.02 {
                continue;
            }
            let stops = ((should + LIFT) / (is + LIFT)).log2();
            let stops = if should >= WHITE { stops.max(0.0) } else { stops };
            let (x, y) = ((at % raw.width) as f32 + 0.5, (at / raw.width) as f32 + 0.5);
            for (i, share) in Self::place(x / raw.width as f32, y / raw.height as f32, is) {
                weight[i] += f64::from(share * t);
                sum[i][0] += f64::from(share * t * stops);
            }
        }
        let much = toned.len() as f64 / look.places.len() as f64;
        look.places = spread(&sum, &weight, PLACES, much * 0.12, much * 0.02).into_iter().map(|v| v[0]).collect();
        Some(look)
    }

    fn tone(&self, v: f32) -> f32 {
        self.curve[(v.clamp(0.0, 65535.0) + 0.5) as usize]
    }
    fn coloured(&self, v: [f32; 3]) -> [f32; 3] {
        let mut out = v;
        for (i, share) in corners(v.map(|v| v / TOP * (SIDE - 1) as f32), [SIDE; 3]) {
            (0..3).for_each(|c| out[c] += share * self.cube[i][c]);
        }
        out
    }
    fn place(u: f32, v: f32, light: f32) -> [(usize, f32); 8] {
        let at = |p: f32, n: usize| (p * n as f32 - 0.5).clamp(0.0, (n - 1) as f32);
        corners([at(u, PLACES[0]), at(v, PLACES[1]), light.min(1.2) / 1.2 * (PLACES[2] - 1) as f32], PLACES)
    }

    /// The camera's value at u, v of the picture for light as `calm::Rooted` keeps it; past 1 where its picture is white.
    pub fn of(&self, light: [f32; 3], u: f32, v: f32) -> [f32; 3] {
        let out = self.coloured(light.map(|v| self.tone(v)));
        let light = (out.iter().sum::<f32>() / 3.0).max(0.0);
        let stops: f32 = Self::place(u, v, light).iter().map(|&(i, share)| share * self.places[i]).sum();
        let by = stops.exp2();
        out.map(|c| (c + LIFT) * by - LIFT)
    }

    /// How far the learned look is from the camera's picture, 0 to 1 a colour.
    pub fn off(&self, raw: &Picture, camera: &Picture) -> f32 {
        let mut off = vec![0.0_f32; raw.rgb.len()];
        by_rows(&mut off, raw.width, |y, row| {
            for (x, out) in row.iter_mut().enumerate() {
                let (u, v) = ((x as f32 + 0.5) / raw.width as f32, (y as f32 + 0.5) / raw.height as f32);
                let is = self.of(raw.at(x, y).map(rooted), u, v);
                let should = camera.at(x, y);
                *out = (0..3).map(|c| (is[c].clamp(0.0, 1.0) - should[c]).abs()).sum::<f32>() / 3.0;
            }
        });
        off.iter().map(|&v| f64::from(v)).sum::<f64>() as f32 / off.len().max(1) as f32
    }
}

impl Look {
    /// For a file without a picture of the camera's: a common screen curve, as light as most photos are.
    pub fn plain(raw: &Picture) -> Self {
        let mut light: Vec<f32> = raw.rgb.iter().map(|c| 0.3 * c[0] + 0.6 * c[1] + 0.1 * c[2]).collect();
        light.sort_by(f32::total_cmp);
        let at = |share: f32| light.get((share * light.len() as f32) as usize).copied().unwrap_or(1.0).max(1e-4);
        let gain = (0.16 / at(0.5)).min(1.6 / at(0.99)).clamp(0.5, 64.0);
        let curve = (0..=usize::from(u16::MAX))
            .map(|v| {
                let v = (v as f32 / 65535.0).powi(2) * gain;
                // Deeper darks and a soft way into white, then on past it.
                let screen = v.powf(1.0 / 2.2);
                let bent = screen * screen * (3.0 - 2.0 * screen);
                if v < 1.0 { screen + 0.35 * (bent - screen) } else { screen }
            })
            .collect();
        Self { curve, cube: vec![[0.0; 3]; SIDE * SIDE * SIDE], places: vec![0.0; PLACES.iter().product()] }
    }
}
