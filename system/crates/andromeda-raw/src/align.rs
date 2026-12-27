//! Where the pixels of the camera's own picture lie on the developed one. Cameras cut a few pixels off, and many also
//! straighten what the lens bent, so the way from one to the other is found in the two pictures themselves.

use crate::picture::Picture;

/// From a place on the camera's picture to the developed one: moved, scaled and bent about the middle. Both places are
/// counted from the middle of their picture, in halves of the camera picture's diagonal.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Way {
    pub scale: f64,
    pub bend: [f64; 2],
    pub shift: [f64; 2],
}

impl Way {
    pub fn go(&self, x: f64, y: f64) -> (f64, f64) {
        let r = x * x + y * y;
        let s = self.scale + r * (self.bend[0] + r * self.bend[1]);
        (s * x + self.shift[0], s * y + self.shift[1])
    }
}

/// A picture as light and dark alone, evened out so that two tellings of one scene look alike.
struct Grey {
    width: usize,
    height: usize,
    v: Vec<f32>,
}
impl Grey {
    fn of(p: &Picture, bend: impl Fn(f32) -> f32) -> Self {
        let v = p.rgb.iter().map(|c| bend(0.3 * c[0] + 0.6 * c[1] + 0.1 * c[2])).collect();
        Self { width: p.width, height: p.height, v }
    }
    fn between(&self, x: f32, y: f32) -> Option<f32> {
        if x < 0.0 || y < 0.0 || x > (self.width - 1) as f32 || y > (self.height - 1) as f32 {
            return None;
        }
        let (x0, y0) = (x as usize, y as usize);
        let (x1, y1) = ((x0 + 1).min(self.width - 1), (y0 + 1).min(self.height - 1));
        let (fx, fy) = (x - x0 as f32, y - y0 as f32);
        let at = |x: usize, y: usize| self.v[y * self.width + x];
        Some(
            (at(x0, y0) * (1.0 - fx) + at(x1, y0) * fx) * (1.0 - fy) + (at(x0, y1) * (1.0 - fx) + at(x1, y1) * fx) * fy,
        )
    }
}

/// How alike two samples are, whatever their brightness and contrast: 1 = the same, 0 = nothing in common. The second
/// value says how much there is to compare.
fn alike(a: &[f32], b: &[f32]) -> (f64, f64) {
    let n = a.len() as f64;
    let mean = |v: &[f32]| v.iter().map(|&v| f64::from(v)).sum::<f64>() / n;
    let (ma, mb) = (mean(a), mean(b));
    let (mut ab, mut aa, mut bb) = (0.0, 0.0, 0.0);
    for (&a, &b) in a.iter().zip(b) {
        let (a, b) = (f64::from(a) - ma, f64::from(b) - mb);
        ab += a * b;
        aa += a * a;
        bb += b * b;
    }
    (ab / (aa * bb).sqrt().max(1e-12), (aa / n).sqrt())
}

const PATCH: i32 = 16; // half its side
const LEAST: f64 = 0.75; // of `alike`
const FLAT: f64 = 0.006; // a patch with less in it says nothing about where it lies

struct Scene {
    camera: Grey,
    raw: Grey,
    half: f64,      // of the camera picture's diagonal, in its pixels
    per_pixel: f64, // pixels of `raw` for one of `camera`, when nothing is bent
}

impl Scene {
    fn on_raw(&self, way: &Way, x: f64, y: f64) -> (f64, f64) {
        let (cx, cy) = ((self.camera.width as f64 - 1.0) / 2.0, (self.camera.height as f64 - 1.0) / 2.0);
        let (u, v) = way.go((x - cx) / self.half, (y - cy) / self.half);
        let to = self.half * self.per_pixel;
        (u * to + (self.raw.width as f64 - 1.0) / 2.0, v * to + (self.raw.height as f64 - 1.0) / 2.0)
    }

    /// How alike the two are around x, y, with the camera's patch moved by dx, dy of its own pixels.
    fn patch(
        &self,
        way: &Way,
        x: f64,
        y: f64,
        (dx, dy): (f64, f64),
        near: &mut Vec<f32>,
        far: &mut Vec<f32>,
    ) -> Option<(f64, f64)> {
        near.clear();
        far.clear();
        for v in (-PATCH..=PATCH).step_by(2) {
            for u in (-PATCH..=PATCH).step_by(2) {
                let (px, py) = (x + f64::from(u), y + f64::from(v));
                let (rx, ry) = self.on_raw(way, px, py);
                near.push(self.camera.between(px as f32, py as f32)?);
                far.push(self.raw.between((rx + dx * self.per_pixel) as f32, (ry + dy * self.per_pixel) as f32)?);
            }
        }
        Some(alike(near, far))
    }

    /// The whole pictures, every few pixels.
    fn whole(&self, way: &Way, step: usize) -> f64 {
        let (mut near, mut far) = (vec![], vec![]);
        for y in (step..self.camera.height - step).step_by(step) {
            for x in (step..self.camera.width - step).step_by(step) {
                let (rx, ry) = self.on_raw(way, x as f64, y as f64);
                if let Some(v) = self.raw.between(rx as f32, ry as f32) {
                    near.push(self.camera.v[y * self.camera.width + x]);
                    far.push(v);
                }
            }
        }
        if near.is_empty() { 0.0 } else { alike(&near, &far).0 }
    }

    /// Where patches all over the picture lie better: x, y, and the way there on `raw`, in halves of the diagonal.
    fn moved(&self, way: &Way, reach: i32) -> Vec<[f64; 4]> {
        const ACROSS: usize = 13;
        const DOWN: usize = 9;
        let mut found = vec![None; ACROSS * DOWN];
        crate::picture::by_rows(&mut found, ACROSS, |row, out| {
            let (mut near, mut far) = (vec![], vec![]);
            let edge = f64::from(PATCH + 2);
            for (column, out) in out.iter_mut().enumerate() {
                let place =
                    |i: usize, n: usize, side: usize| edge + (side as f64 - 2.0 * edge) * (i as f64 + 0.5) / n as f64;
                let (x, y) = (place(column, ACROSS, self.camera.width), place(row, DOWN, self.camera.height));
                let mut at =
                    |dx: f64, dy: f64| self.patch(way, x, y, (dx, dy), &mut near, &mut far).unwrap_or((-1.0, 0.0));
                let mut best = (-1.0, 0, 0);
                let mut detail = 0.0;
                for dy in -reach..=reach {
                    for dx in -reach..=reach {
                        let (score, much) = at(f64::from(dx), f64::from(dy));
                        detail = much;
                        if score > best.0 {
                            best = (score, dx, dy);
                        }
                    }
                }
                if best.0 < LEAST || detail < FLAT || best.1.abs() == reach || best.2.abs() == reach {
                    continue;
                }
                // The top of the curve through the best one and its neighbours.
                let (dx, dy) = (f64::from(best.1), f64::from(best.2));
                let mut top = |ax: f64, ay: f64| {
                    let (before, after) = (at(dx - ax, dy - ay).0, at(dx + ax, dy + ay).0);
                    let bow = before - 2.0 * best.0 + after;
                    if bow < -1e-9 { (0.5 * (before - after) / bow).clamp(-0.5, 0.5) } else { 0.0 }
                };
                let (dx, dy) = (dx + top(1.0, 0.0), dy + top(0.0, 1.0));
                let (cx, cy) = ((self.camera.width as f64 - 1.0) / 2.0, (self.camera.height as f64 - 1.0) / 2.0);
                let (u, v) = ((x - cx) / self.half, (y - cy) / self.half);
                let (tu, tv) = way.go(u, v);
                *out = Some([u, v, tu + dx / self.half, tv + dy / self.half]);
            }
        });
        found.into_iter().flatten().collect()
    }
}

/// The least squares answer of A x = b, by its normal equations.
fn solved<const N: usize>(rows: &[([f64; N], f64, f64)]) -> Option<[f64; N]> {
    let mut m = [[0.0; N]; N];
    let mut b = [0.0; N];
    for (a, value, weight) in rows {
        for i in 0..N {
            b[i] += weight * a[i] * value;
            for j in 0..N {
                m[i][j] += weight * a[i] * a[j];
            }
        }
    }
    for i in 0..N {
        let pivot = (i..N).max_by(|&p, &q| m[p][i].abs().total_cmp(&m[q][i].abs()))?;
        if m[pivot][i].abs() < 1e-12 {
            return None;
        }
        m.swap(i, pivot);
        b.swap(i, pivot);
        for j in 0..N {
            if j != i {
                let by = m[j][i] / m[i][i];
                (i..N).for_each(|k| m[j][k] -= by * m[i][k]);
                b[j] -= by * b[i];
            }
        }
    }
    Some(std::array::from_fn(|i| b[i] / m[i][i]))
}

/// The way that most of the patches agree on, and how far off the middle one of them is.
fn agreed(moved: &[[f64; 4]], bent: bool) -> Option<(Way, f64, usize)> {
    let mut weights = vec![1.0; moved.len()];
    let mut out = None;
    for _ in 0..12 {
        let mut rows = Vec::with_capacity(moved.len() * 2);
        for ([x, y, u, v], &w) in moved.iter().zip(&weights) {
            let r = x * x + y * y;
            let bow = |c: f64| if bent { [c * r, c * r * r] } else { [0.0; 2] };
            rows.push(([*x, bow(*x)[0], bow(*x)[1], 1.0, 0.0], *u, w));
            rows.push(([*y, bow(*y)[0], bow(*y)[1], 0.0, 1.0], *v, w));
        }
        if !bent {
            rows.push(([0.0, 1.0, 0.0, 0.0, 0.0], 0.0, 1.0));
            rows.push(([0.0, 0.0, 1.0, 0.0, 0.0], 0.0, 1.0));
        }
        let [scale, b1, b2, dx, dy] = solved(&rows)?;
        let way = Way { scale, bend: [b1, b2], shift: [dx, dy] };
        let off: Vec<f64> =
            moved.iter().map(|[x, y, u, v]| (way.go(*x, *y).0 - u).hypot(way.go(*x, *y).1 - v)).collect();
        let mut sorted = off.clone();
        sorted.sort_by(f64::total_cmp);
        let middle = sorted[sorted.len() / 2];
        let far = (3.0 * middle).max(1e-4);
        weights = off.iter().map(|o| if *o > far { 0.0 } else { (1.0 - (o / far).powi(2)).powi(2) }).collect();
        out = Some((way, middle, off.iter().filter(|o| **o <= far).count()));
    }
    out
}

/// In less than this there is nothing to compare.
const LEAST_SIDE: usize = 160;

/// `camera` in its own light, `raw` in linear light; `per_pixel`: pixels of `raw` for one of `camera`. None when the two don't show the
/// same scene.
pub fn way(camera: &Picture, raw: &Picture, per_pixel: f64) -> Option<Way> {
    if [camera.width, camera.height, raw.width, raw.height].iter().any(|&side| side < LEAST_SIDE) {
        return None;
    }
    let straight = Way { scale: 1.0, bend: [0.0; 2], shift: [0.0; 2] };
    let level = |by: usize| {
        let (c, r) = (camera.within(camera.width.max(camera.height) / by), raw.within(raw.width.max(raw.height) / by));
        let ratio = (r.width as f64 / raw.width as f64) / (c.width as f64 / camera.width as f64);
        Scene {
            half: (c.width as f64).hypot(c.height as f64) / 2.0,
            per_pixel: per_pixel * ratio,
            camera: Grey::of(&c, |v| v),
            raw: Grey::of(&r, |v| (v + 1.0 / 1024.0).log2() / 10.0),
        }
    };
    // Coarse first: scale and shift of the whole.
    let small = level(8);
    let mut best = (small.whole(&straight, 2), straight);
    for (steps, by) in [(6, 0.01), (4, 0.004)] {
        let from = best.1;
        for s in -4..=4 {
            for v in -steps..=steps {
                for u in -steps..=steps {
                    let way = Way {
                        scale: from.scale + f64::from(s) * by * 1.5,
                        bend: [0.0; 2],
                        shift: [from.shift[0] + f64::from(u) * by, from.shift[1] + f64::from(v) * by],
                    };
                    let score = small.whole(&way, 3);
                    if score > best.0 {
                        best = (score, way);
                    }
                }
            }
        }
    }
    log::debug!("alike {:.3} {:?}", best.0, best.1);
    if best.0 < 0.5 {
        return None;
    }
    let mut now = best.1;
    for (by, reach, bent) in [(4, 5, false), (2, 5, true), (1, 4, true), (1, 2, true)] {
        let scene = level(by);
        let moved = scene.moved(&now, reach);
        // A bend is only told apart from a scale with patches in every quarter.
        let quarters = [(1.0, 1.0), (1.0, -1.0), (-1.0, 1.0), (-1.0, -1.0)];
        let spread = quarters
            .iter()
            .filter(|(a, b)| moved.iter().filter(|m| m[0] * a > 0.2 && m[1] * b > 0.1).count() >= 2)
            .count();
        if moved.len() < 6 {
            continue;
        }
        let Some((way, off, count)) = agreed(&moved, bent && spread == 4 && moved.len() >= 20) else { continue };
        log::debug!("by {by}: {} patches, {count} agree, {:.2} pixels off, {way:?}", moved.len(), off * scene.half);
        if count >= 6 && count * 2 >= moved.len() && off * scene.half < 1.5 {
            now = way;
        }
    }
    Some(now)
}
