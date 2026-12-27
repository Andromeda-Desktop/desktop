//! A scan or a photo of a sheet made into a clean page: the sheet cut out of what lies around it, straight, the right
//! way up and evenly lit. Every step is taken only on good evidence: a page left as it came is better than a lost word.

/// Pixels in rows without gaps, red, green and blue.
pub struct Photo<'a> {
    pub width: usize,
    pub height: usize,
    pub rgb: &'a [u8],
}

pub type Point = (f64, f64);

/// What is to be done with a picture of a sheet.
#[derive(Clone, Debug, PartialEq)]
pub struct Look {
    /// The sheet's corners in the picture, clockwise from the one that is the top left when the picture is held as it is.
    pub sheet: Option<[Point; 4]>,
    /// How far the lines of the sheet still lean, in degrees clockwise.
    pub lean: f64,
    /// Quarter turns clockwise that bring it upright.
    pub turns: u8,
    /// Mostly paper, not a photo of something else.
    pub paper: bool,
    /// How uneven its light is: 0 even and white.
    pub shade: f64,
}

/// A page made from a picture.
pub struct Sheet {
    pub width: usize,
    pub height: usize,
    /// One byte for a pixel without colours, else three.
    pub pixels: Vec<u8>,
    pub gray: bool,
}

/// Pixels along the longer side of the picture that is looked at.
const WORK: usize = 1200;
/// The same where letters are told apart.
const FINE: usize = 1800;
/// Less than this is left: nobody sees it, and each new sampling costs some sharpness.
const LEAST_LEAN: f64 = 0.15;
const MOST_LEAN: f64 = 15.0;

struct Gray {
    w: usize,
    h: usize,
    px: Vec<f32>,
}

impl Gray {
    fn at(&self, x: f64, y: f64) -> Option<f32> {
        if x < 0.0 || y < 0.0 || x > (self.w - 1) as f64 || y > (self.h - 1) as f64 {
            return None;
        }
        let (x0, y0) = (x as usize, y as usize);
        let (x1, y1) = ((x0 + 1).min(self.w - 1), (y0 + 1).min(self.h - 1));
        let (fx, fy) = ((x - x0 as f64) as f32, (y - y0 as f64) as f32);
        let top = self.px[y0 * self.w + x0] * (1.0 - fx) + self.px[y0 * self.w + x1] * fx;
        let low = self.px[y1 * self.w + x0] * (1.0 - fx) + self.px[y1 * self.w + x1] * fx;
        Some(top * (1.0 - fy) + low * fy)
    }

    fn turned(&self) -> Self {
        let mut px = vec![0.0; self.px.len()];
        for y in 0..self.h {
            for x in 0..self.w {
                px[x * self.h + (self.h - 1 - y)] = self.px[y * self.w + x];
            }
        }
        Self { w: self.h, h: self.w, px }
    }

    fn blurred(&self, r: usize) -> Self {
        let mut out = self.px.clone();
        let mut line = Vec::new();
        for y in 0..self.h {
            line.clear();
            line.extend_from_slice(&out[y * self.w..(y + 1) * self.w]);
            smooth(&line, r, |x, v| out[y * self.w + x] = v);
        }
        for x in 0..self.w {
            line.clear();
            line.extend((0..self.h).map(|y| out[y * self.w + x]));
            smooth(&line, r, |y, v| out[y * self.w + x] = v);
        }
        Self { w: self.w, h: self.h, px: out }
    }
}

/// The mean of each value and the `r` on both sides.
fn smooth(line: &[f32], r: usize, mut put: impl FnMut(usize, f32)) {
    let n = line.len();
    let mut sum: f64 = line.iter().take(r + 1).map(|&v| f64::from(v)).sum();
    for i in 0..n {
        let (from, to) = (i.saturating_sub(r), (i + r).min(n - 1));
        put(i, (sum / (to - from + 1) as f64) as f32);
        if i + r + 1 < n {
            sum += f64::from(line[i + r + 1]);
        }
        if i >= r {
            sum -= f64::from(line[i - r]);
        }
    }
}

/// The picture smaller, as mean light, and how colourful each of its places is (0 to 255).
fn small(photo: &Photo<'_>, long: usize) -> (Gray, Vec<f32>, f64) {
    let scale = (long as f64 / photo.width.max(photo.height) as f64).min(1.0);
    let w = ((photo.width as f64 * scale).round() as usize).max(1);
    let h = ((photo.height as f64 * scale).round() as usize).max(1);
    let mut sums = vec![[0_u32; 4]; w * h];
    let columns: Vec<usize> = (0..photo.width).map(|x| (x * w / photo.width).min(w - 1)).collect();
    for y in 0..photo.height {
        let row = &mut sums[(y * h / photo.height).min(h - 1) * w..][..w];
        for (px, &x) in photo.rgb[y * photo.width * 3..].as_chunks::<3>().0.iter().zip(&columns) {
            let s = &mut row[x];
            s[0] += u32::from(px[0]);
            s[1] += u32::from(px[1]);
            s[2] += u32::from(px[2]);
            s[3] += 1;
        }
    }
    let mut light = Vec::with_capacity(w * h);
    let mut color = Vec::with_capacity(w * h);
    for s in sums {
        let n = s[3].max(1) as f32;
        let c = [s[0] as f32 / n, s[1] as f32 / n, s[2] as f32 / n];
        light.push(c[0] * 0.299 + c[1] * 0.587 + c[2] * 0.114);
        color.push(c[0].max(c[1]).max(c[2]) - c[0].min(c[1]).min(c[2]));
    }
    (Gray { w, h, px: light }, color, scale)
}

// ---- the sheet ----

/// x * nx + y * ny = d, with the normal toward the inside of the sheet.
#[derive(Clone, Copy, Debug)]
struct Edge {
    nx: f64,
    ny: f64,
    d: f64,
    /// The picture's own border: the sheet goes on past it.
    border: bool,
}

fn cross(a: Edge, b: Edge) -> Option<Point> {
    let det = a.nx * b.ny - a.ny * b.nx;
    (det.abs() > 0.2).then(|| ((a.d * b.ny - b.d * a.ny) / det, (a.nx * b.d - b.nx * a.d) / det))
}

/// Share of the side from `a` to `b` where the paper inside is lighter than all that lies near outside, and by how much.
fn step(light: &Gray, a: Point, b: Point, n: (f64, f64)) -> (f64, f64) {
    const LEAST: f32 = 9.0;
    let long = (b.0 - a.0).hypot(b.1 - a.1);
    let count = (long / 3.0).max(8.0) as usize;
    let (mut held, mut seen, mut rise) = (0, 0, 0.0);
    for i in 0..count {
        let t = 0.03 + 0.94 * (i as f64 + 0.5) / count as f64;
        let (x, y) = (a.0 + (b.0 - a.0) * t, a.1 + (b.1 - a.1) * t);
        let val = |off: f64| light.at(x + n.0 * off, y + n.1 * off);
        let Some(inside) = [4.0, 8.0].into_iter().filter_map(val).reduce(f32::max) else { continue };
        let Some(outside) = [-3.5, -7.0, -12.0, -18.0].into_iter().filter_map(val).reduce(f32::max) else { continue };
        seen += 1;
        if inside - outside >= LEAST {
            held += 1;
            rise += f64::from(inside - outside);
        }
    }
    if seen * 2 < count { (0.0, 0.0) } else { (f64::from(held) / f64::from(seen as u32), rise / f64::from(held.max(1))) }
}

/// The lines along which one side is lighter for long, for each side of a sheet: left, top, right, bottom.
fn edges(light: &Gray) -> [Vec<Edge>; 4] {
    const TILTS: usize = 81; // from -40 to 40 degrees
    let (w, h) = (light.w, light.h);
    let reach = (w as f64).hypot(h as f64).ceil() as usize;
    let slots = 2 * reach + 1;
    let mut votes = vec![vec![0.0_f32; TILTS * slots]; 4];
    let waves: Vec<(f64, f64)> = (0..TILTS).map(|i| (i as f64 - 40.0).to_radians().sin_cos()).collect();
    for y in 2..h - 2 {
        for x in 2..w - 2 {
            let i = y * w + x;
            let p = &light.px;
            let gx = p[i + 2] - p[i - 2] + (p[i + 1] - p[i - 1]);
            let gy = p[i + 2 * w] - p[i - 2 * w] + (p[i + w] - p[i - w]);
            let strong = gx.hypot(gy);
            if strong < 12.0 {
                continue;
            }
            // Which side it could be, and how the edge is tilted against that side held straight.
            let (side, tilt) = if gx.abs() >= gy.abs() {
                (if gx > 0.0 { 0 } else { 2 }, f64::from(gy / gx).atan())
            } else {
                (if gy > 0.0 { 1 } else { 3 }, f64::from(-gx / gy).atan())
            };
            let at = tilt.to_degrees().round() as i64 + 40;
            let weight = strong.min(60.0);
            for t in at - 2..=at + 2 {
                let Ok(t) = usize::try_from(t) else { continue };
                let Some(&(sin, cos)) = waves.get(t) else { continue };
                let (nx, ny) = if side % 2 == 0 { (cos, sin) } else { (-sin, cos) };
                let d = (x as f64 * nx + y as f64 * ny).round() as i64 + reach as i64;
                votes[side][t * slots + d as usize] += weight;
            }
        }
    }
    let mut out: [Vec<Edge>; 4] = std::array::from_fn(|_| Vec::new());
    for (side, votes) in votes.iter_mut().enumerate() {
        let long = if side % 2 == 0 { h } else { w } as f32;
        while out[side].len() < 14 {
            let Some((best, &most)) = votes.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)) else { break };
            if most < long * 0.25 * 12.0 {
                break;
            }
            let (t, d) = (best / slots, best % slots);
            let (sin, cos) = waves[t];
            let (nx, ny) = if side % 2 == 0 { (cos, sin) } else { (-sin, cos) };
            let sign = if side < 2 { 1.0 } else { -1.0 };
            out[side].push(Edge { nx: nx * sign, ny: ny * sign, d: (d as f64 - reach as f64) * sign, border: false });
            for t in t.saturating_sub(3)..(t + 4).min(TILTS) {
                for d in d.saturating_sub(6)..(d + 7).min(slots) {
                    votes[t * slots + d] = 0.0;
                }
            }
        }
    }
    let (right, low) = ((w - 1) as f64, (h - 1) as f64);
    for (side, edge) in [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (-1.0, 0.0, -right), (0.0, -1.0, -low)].into_iter().enumerate() {
        out[side].push(Edge { nx: edge.0, ny: edge.1, d: edge.2, border: true });
    }
    out
}

fn area(q: &[Point; 4]) -> f64 {
    (0..4).map(|i| q[i].0 * q[(i + 1) % 4].1 - q[(i + 1) % 4].0 * q[i].1).sum::<f64>() / 2.0
}

fn inside(q: &[Point; 4], x: f64, y: f64) -> bool {
    (0..4).all(|i| {
        let (a, b) = (q[i], q[(i + 1) % 4]);
        (b.0 - a.0) * (y - a.1) - (b.1 - a.1) * (x - a.0) >= 0.0
    })
}

/// Light in equal steps for equal shares, as an edge in the shadow is as much of an edge: a tenth less light is 10 less.
fn steps(light: &Gray) -> Gray {
    Gray { w: light.w, h: light.h, px: light.px.iter().map(|v| 100.0 * (v + 12.0).ln()).collect() }
}

/// Whether there is paper along the side from `a` to `b`, and not what the sheet lies on.
fn covered(real: &Gray, q: &[Point; 4], a: Point, b: Point, n: (f64, f64)) -> bool {
    let mut within: Vec<f32> = (1..12)
        .flat_map(|j| (1..12).map(move |i| (f64::from(i) / 12.0, f64::from(j) / 12.0)))
        .filter_map(|(u, v)| {
            let mix = |a: Point, b: Point, t: f64| (a.0 + (b.0 - a.0) * t, a.1 + (b.1 - a.1) * t);
            let p = mix(mix(q[0], q[1], u), mix(q[3], q[2], u), v);
            real.at(p.0, p.1)
        })
        .collect();
    let paper = percentile(&mut within, 0.6);
    let held = (0..40)
        .filter(|i| {
            let t = 0.02 + 0.96 * f64::from(*i) / 39.0;
            let (x, y) = (a.0 + (b.0 - a.0) * t, a.1 + (b.1 - a.1) * t);
            [3.0, 7.0].iter().filter_map(|off| real.at(x + n.0 * off, y + n.1 * off)).reduce(f32::max).is_some_and(|v| v > paper * 0.6)
        })
        .count();
    held >= 36
}

/// Corners clockwise from the top left, in pixels of `light`, which is `real` in `steps`.
fn sheet(light: &Gray, real: &Gray, color: &[f32]) -> Option<[Point; 4]> {
    let (w, h) = (light.w as f64, light.h as f64);
    let all = edges(light);
    let mut best: Option<(f64, [Point; 4], [Edge; 4])> = None;
    for &left in &all[0] {
        for &top in &all[1] {
            let Some(a) = cross(left, top) else { continue };
            for &right in &all[2] {
                let Some(b) = cross(top, right) else { continue };
                if b.0 - a.0 < w * 0.3 {
                    continue;
                }
                for &bottom in &all[3] {
                    let sides = [left, top, right, bottom];
                    let borders = sides.iter().filter(|e| e.border).count();
                    // One side alone is as likely the edge of a picture on the page.
                    if borders > 2 {
                        continue;
                    }
                    let (Some(c), Some(d)) = (cross(right, bottom), cross(bottom, left)) else { continue };
                    let q = [a, b, c, d];
                    let slack = w.max(h) * 0.08; // a corner may lie outside the photo
                    if q.iter().any(|p| p.0 < -slack || p.1 < -slack || p.0 > w + slack || p.1 > h + slack) {
                        continue;
                    }
                    let share = area(&q) / (w * h);
                    if share < 0.2 || c.1 - b.1 < h * 0.2 || d.1 - a.1 < h * 0.2 || c.0 - d.0 < w * 0.2 {
                        continue;
                    }
                    // The most it can get before its sides are looked at.
                    let bound = share.sqrt() * 4.0;
                    if best.as_ref().is_some_and(|b| b.0 >= bound) {
                        continue;
                    }
                    let mut score = 0.0;
                    let mut good = true;
                    for (i, side) in sides.iter().enumerate() {
                        if side.border {
                            score += 0.45;
                            continue;
                        }
                        // Left runs from d to a, top from a to b, and so on.
                        let (from, to) = (q[(i + 3) % 4], q[i]);
                        let (held, rise) = step(light, from, to, (side.nx, side.ny));
                        let least = if borders > 1 { 0.93 } else { 0.8 };
                        if held < least || (borders > 1 && rise < 40.0) {
                            good = false;
                            break;
                        }
                        score += held * (0.7 + 0.3 * (rise / 60.0).min(1.0));
                    }
                    let score = score * share.sqrt();
                    if good
                        && best.as_ref().is_none_or(|b| score > b.0)
                        && (0..4).all(|i| !sides[i].border || covered(real, &q, q[(i + 3) % 4], q[i], (sides[i].nx, sides[i].ny)))
                    {
                        best = Some((score, q, sides));
                    }
                }
            }
        }
    }
    let (_, q, mut sides) = best?;
    // Paper: mostly empty, and without much colour.
    let dark = ink(real);
    let (mut all, mut plain, mut empty) = (0, 0, 0);
    for y in 0..light.h {
        for x in 0..light.w {
            if inside(&q, x as f64, y as f64) {
                all += 1;
                plain += usize::from(color[y * light.w + x] < 70.0);
                empty += usize::from(dark.px[y * light.w + x] == 0.0);
            }
        }
    }
    if all == 0 || plain * 10 < all * 6 || empty * 10 < all * 5 {
        return None;
    }
    // Each side again, from where the light changes the most near it.
    for (i, side) in sides.iter_mut().enumerate() {
        if !side.border {
            *side = refined(light, q[(i + 3) % 4], q[i], *side);
        }
    }
    // No hand holds a camera, or lays a sheet, as straight as this: it is a field printed on the page.
    if sides.iter().all(|e| e.border || e.nx.abs().min(e.ny.abs()) < 0.003) {
        return None;
    }
    // A hair inside: the very edge is half table, and curls.
    for side in &mut sides {
        if !side.border {
            side.d += 0.6;
        }
    }
    let [left, top, right, bottom] = sides;
    let q = [cross(left, top)?, cross(top, right)?, cross(right, bottom)?, cross(bottom, left)?];
    Some(q)
}

fn refined(light: &Gray, a: Point, b: Point, edge: Edge) -> Edge {
    let long = (b.0 - a.0).hypot(b.1 - a.1);
    let count = (long / 2.0) as usize;
    let along = ((b.0 - a.0) / long, (b.1 - a.1) / long);
    let mut at: Vec<(f64, f64)> = Vec::new(); // along the side, across it
    for i in 0..count {
        let t = long * (0.04 + 0.92 * i as f64 / count as f64);
        let (x, y) = (a.0 + along.0 * t, a.1 + along.1 * t);
        let val = |off: f64| light.at(x + edge.nx * off, y + edge.ny * off);
        let mut most = (4.0_f32, None);
        for k in -10..=10 {
            let off = f64::from(k) * 0.5;
            if let (Some(p), Some(m)) = (val(off + 1.5), val(off - 1.5))
                && p - m > most.0
            {
                most = (p - m, Some(off));
            }
        }
        at.extend(most.1.map(|off| (t, off)));
    }
    for _ in 0..4 {
        if at.len() < 8 {
            return edge;
        }
        let (slope, shift) = fit(&at);
        let mut off: Vec<f32> = at.iter().map(|p| (p.1 - slope * p.0 - shift).abs() as f32).collect();
        let keep = f64::from(percentile(&mut off, 0.7)).max(0.4) * 1.5;
        at.retain(|p| (p.1 - slope * p.0 - shift).abs() <= keep);
    }
    if at.len() < 8 {
        return edge;
    }
    let (slope, shift) = fit(&at);
    let p = |t: f64| {
        let off = slope * t + shift;
        (a.0 + along.0 * t + edge.nx * off, a.1 + along.1 * t + edge.ny * off)
    };
    let (p0, p1) = (p(0.0), p(long));
    let n = (p1.0 - p0.0).hypot(p1.1 - p0.1);
    let (mut nx, mut ny) = (-(p1.1 - p0.1) / n, (p1.0 - p0.0) / n);
    if nx * edge.nx + ny * edge.ny < 0.0 {
        (nx, ny) = (-nx, -ny);
    }
    Edge { nx, ny, d: p0.0 * nx + p0.1 * ny, border: false }
}

fn fit(at: &[(f64, f64)]) -> (f64, f64) {
    let n = at.len() as f64;
    let (mx, my) = (at.iter().map(|p| p.0).sum::<f64>() / n, at.iter().map(|p| p.1).sum::<f64>() / n);
    let xx: f64 = at.iter().map(|p| (p.0 - mx) * (p.0 - mx)).sum();
    let xy: f64 = at.iter().map(|p| (p.0 - mx) * (p.1 - my)).sum();
    let slope = if xx > 0.0 { xy / xx } else { 0.0 };
    (slope, my - slope * mx)
}

fn percentile(values: &mut [f32], share: f64) -> f32 {
    if values.is_empty() {
        return 0.0;
    }
    let at = ((values.len() - 1) as f64 * share) as usize;
    *values.select_nth_unstable_by(at, f32::total_cmp).1
}

// ---- where the sheet comes to lie ----

/// The nine numbers that take a place on the page (0 to 1 both ways) to one in the picture.
type Map = [f64; 9];

fn map(q: &[Point; 4]) -> Map {
    // Heckbert's square to quadrilateral.
    let [a, b, c, d] = *q;
    let (sx, sy) = (a.0 - b.0 + c.0 - d.0, a.1 - b.1 + c.1 - d.1);
    let (dx1, dy1, dx2, dy2) = (b.0 - c.0, b.1 - c.1, d.0 - c.0, d.1 - c.1);
    let det = dx1 * dy2 - dx2 * dy1;
    let (g, h) = if det.abs() < 1e-9 { (0.0, 0.0) } else { ((sx * dy2 - dx2 * sy) / det, (dx1 * sy - sx * dy1) / det) };
    [b.0 - a.0 + g * b.0, d.0 - a.0 + h * d.0, a.0, b.1 - a.1 + g * b.1, d.1 - a.1 + h * d.1, a.1, g, h, 1.0]
}

fn go(m: &Map, u: f64, v: f64) -> Point {
    let w = m[6] * u + m[7] * v + m[8];
    ((m[0] * u + m[1] * v + m[2]) / w, (m[3] * u + m[4] * v + m[5]) / w)
}

/// From the picture back to the page.
fn inverse(m: &Map) -> Map {
    let c = |a: usize, b: usize, c: usize, d: usize| m[a] * m[b] - m[c] * m[d];
    [c(4, 8, 5, 7), c(2, 7, 1, 8), c(1, 5, 2, 4), c(5, 6, 3, 8), c(0, 8, 2, 6), c(2, 3, 0, 5), c(3, 7, 4, 6), c(1, 6, 0, 7), c(0, 4, 1, 3)]
}

/// Width by height of the sheet itself: a sheet seen at an angle looks shorter than it is (Zhang and He, "Whiteboard
/// scanning and image enhancement", 2003). `size`: of the picture, whose middle the camera looked at.
fn shape(q: &[Point; 4], size: (f64, f64)) -> f64 {
    let side = |a: Point, b: Point| (a.0 - b.0).hypot(a.1 - b.1);
    let plain = (side(q[0], q[1]) + side(q[3], q[2])) / (side(q[0], q[3]) + side(q[1], q[2]));
    let p = |i: usize| [q[i].0 - size.0 / 2.0, q[i].1 - size.1 / 2.0, 1.0];
    let x = |a: [f64; 3], b: [f64; 3]| [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    let dot = |a: [f64; 3], b: [f64; 3]| a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    // In their order: top left, top right, bottom left, bottom right.
    let (m1, m2, m3, m4) = (p(0), p(1), p(3), p(2));
    let k2 = dot(x(m1, m4), m3) / dot(x(m2, m4), m3);
    let k3 = dot(x(m1, m4), m2) / dot(x(m3, m4), m2);
    let n2: [f64; 3] = std::array::from_fn(|i| k2 * m2[i] - m1[i]);
    let n3: [f64; 3] = std::array::from_fn(|i| k3 * m3[i] - m1[i]);
    if n2[2].abs() < 0.02 || n3[2].abs() < 0.02 {
        return plain; // seen from right above
    }
    let f2 = -(n2[0] * n3[0] + n2[1] * n3[1]) / (n2[2] * n3[2]);
    // A lens takes in between a half and four times the picture's longer side.
    let long = size.0.max(size.1);
    if !(f2.is_finite() && f2 > (long * 0.45).powi(2) && f2 < (long * 4.0).powi(2)) {
        return plain;
    }
    let real = ((n2[0] * n2[0] + n2[1] * n2[1]) / f2 + n2[2] * n2[2]).sqrt() / ((n3[0] * n3[0] + n3[1] * n3[1]) / f2 + n3[2] * n3[2]).sqrt();
    if real.is_finite() && (real / plain).ln().abs() < 0.5 { real } else { plain }
}

/// Paper is mostly of a few shapes: one this near to them is taken for it. Width by height, held upright.
fn papers(shape: f64, tolerance: f64) -> f64 {
    let (tall, flip) = if shape > 1.0 { (1.0 / shape, true) } else { (shape, false) };
    let near = [1.0 / std::f64::consts::SQRT_2, 8.5 / 11.0, 8.5 / 14.0].into_iter().min_by(|a, b| (a - tall).abs().total_cmp(&(b - tall).abs()));
    let tall = near.filter(|n| (n / tall).ln().abs() < tolerance).unwrap_or(tall);
    if flip { 1.0 / tall } else { tall }
}

// ---- lines of text ----

/// How much darker than the paper around it each place is.
fn ink(light: &Gray) -> Gray {
    let r = (light.w.max(light.h) / 60).max(4);
    // The lightest around, then smooth: the paper without its letters.
    let cell = r;
    let (cw, ch) = (light.w.div_ceil(cell), light.h.div_ceil(cell));
    let mut paper = vec![0.0_f32; cw * ch];
    let mut values = Vec::new();
    for cy in 0..ch {
        for cx in 0..cw {
            values.clear();
            for y in cy * cell..((cy + 1) * cell).min(light.h) {
                values.extend_from_slice(&light.px[y * light.w + cx * cell..y * light.w + ((cx + 1) * cell).min(light.w)]);
            }
            paper[cy * cw + cx] = percentile(&mut values, 0.9);
        }
    }
    let mut wide = vec![0.0_f32; cw * ch];
    for cy in 0..ch {
        for cx in 0..cw {
            let mut most = 0.0_f32;
            for y in cy.saturating_sub(1)..(cy + 2).min(ch) {
                for x in cx.saturating_sub(1)..(cx + 2).min(cw) {
                    most = most.max(paper[y * cw + x]);
                }
            }
            wide[cy * cw + cx] = most;
        }
    }
    let wide = Gray { w: cw, h: ch, px: wide };
    let mut px = Vec::with_capacity(light.px.len());
    for y in 0..light.h {
        let gy = ((y as f64 + 0.5) / cell as f64 - 0.5).clamp(0.0, (ch - 1) as f64);
        for x in 0..light.w {
            let gx = ((x as f64 + 0.5) / cell as f64 - 0.5).clamp(0.0, (cw - 1) as f64);
            let paper = wide.at(gx, gy).unwrap_or(255.0).max(1.0);
            let dark = 1.0 - light.px[y * light.w + x] / paper;
            px.push(if dark > 0.18 { dark.min(0.8) } else { 0.0 });
        }
    }
    Gray { w: light.w, h: light.h, px }
}

const STRIP: usize = 8;

/// Sums along each row in strips across the picture: tilted rows are strips moved against each other.
fn strips(ink: &Gray) -> Vec<Vec<f32>> {
    // The outermost parts hold the scanner's edges and other sheets.
    let (x0, x1, y0, y1) = (ink.w * 4 / 100, ink.w * 96 / 100, ink.h * 4 / 100, ink.h * 96 / 100);
    (x0..x1).step_by(STRIP).map(|x| (y0..y1).map(|y| ink.px[y * ink.w + x..y * ink.w + (x + STRIP).min(x1)].iter().sum()).collect()).collect()
}

/// The rows of the picture when its lines lean by this much.
fn rows(strips: &[Vec<f32>], degrees: f64) -> Vec<f32> {
    let n = strips.first().map_or(0, Vec::len);
    let mut out = vec![0.0_f32; n];
    let tan = degrees.to_radians().tan();
    for (k, strip) in strips.iter().enumerate() {
        let off = (k as f64 - strips.len() as f64 / 2.0) * STRIP as f64 * tan;
        let whole = off.floor();
        let part = (off - whole) as f32;
        let whole = whole as i64;
        for (y, out) in out.iter_mut().enumerate() {
            let at = y as i64 + whole;
            let get = |i: i64| usize::try_from(i).ok().and_then(|i| strip.get(i)).copied().unwrap_or(0.0);
            *out += get(at) * (1.0 - part) + get(at + 1) * part;
        }
    }
    out
}

/// How sharply rows full of ink and empty ones follow each other.
fn sharp(rows: &[f32]) -> f64 {
    rows.windows(3).map(|w| f64::from(w[2] - w[0]).powi(2)).sum()
}

/// The lean of the lines in degrees, how sharp the rows are there, and how much sharper than at other angles.
fn lean(strips: &[Vec<f32>]) -> (f64, f64, f64) {
    let mut coarse: Vec<(f64, f64)> = (-60..=60).map(|i| f64::from(i) * MOST_LEAN / 60.0).map(|d| (d, sharp(&rows(strips, d)))).collect();
    let Some(&(best, most)) = coarse.iter().max_by(|a, b| a.1.total_cmp(&b.1)) else { return (0.0, 0.0, 0.0) };
    coarse.retain(|c| (c.0 - best).abs() > 1.5);
    let mut others: Vec<f32> = coarse.iter().map(|c| c.1 as f32).collect();
    let usual = f64::from(percentile(&mut others, 0.5)).max(1e-6);
    let fine = |around: f64, by: f64| {
        (-6..=6)
            .map(|i| around + f64::from(i) * by)
            .map(|d| (d, sharp(&rows(strips, d))))
            .max_by(|a, b| a.1.total_cmp(&b.1))
            .unwrap_or((around, most))
    };
    let (best, _) = fine(best, 0.05);
    let (best, most) = fine(best, 0.01);
    (best, most, most / usual)
}

/// Pixels along each side of the picture of a letter that is told from its overturned twin.
pub const LETTER: usize = 20;
const MOST_LETTERS: usize = 900;

/// Places on the page that are as large as letters or words, each as a small square picture of its ink with what stands
/// close to it. 0 paper, 1 ink.
fn letters(ink: &[f32], w: usize, h: usize) -> Vec<[f32; LETTER * LETTER]> {
    // What touches belongs together.
    let mut of = vec![0_u32; w * h];
    let mut boxes: Vec<[usize; 4]> = Vec::new();
    let mut waiting = Vec::new();
    for start in 0..w * h {
        if ink[start] <= 0.0 || of[start] != 0 {
            continue;
        }
        let name = boxes.len() as u32 + 1;
        let mut b = [w, h, 0, 0];
        of[start] = name;
        waiting.push(start);
        while let Some(i) = waiting.pop() {
            let (x, y) = (i % w, i / w);
            b = [b[0].min(x), b[1].min(y), b[2].max(x), b[3].max(y)];
            for yy in y.saturating_sub(1)..(y + 2).min(h) {
                for xx in x.saturating_sub(1)..(x + 2).min(w) {
                    let j = yy * w + xx;
                    if ink[j] > 0.0 && of[j] == 0 {
                        of[j] = name;
                        waiting.push(j);
                    }
                }
            }
        }
        boxes.push(b);
    }
    let mut places = Vec::new(); // the middle and the height
    for [x0, y0, x1, y1] in boxes {
        let (bw, bh) = (x1 - x0 + 1, y1 - y0 + 1);
        if !(9..=90).contains(&bh) || bw * 5 < bh || bw > bh * 14 {
            continue;
        }
        let n = ((bw as f64 / bh as f64 / 1.3).round() as usize).max(1);
        for i in 0..n {
            places.push((x0 as f64 + bw as f64 * (i as f64 + 0.5) / n as f64, (y0 + y1 + 1) as f64 / 2.0, bh as f64));
        }
    }
    let every = places.len().div_ceil(MOST_LETTERS).max(1);
    let ink = Gray { w, h, px: ink.to_vec() };
    places
        .iter()
        .step_by(every)
        .map(|&(cx, cy, high)| {
            let step = high * 1.6 / LETTER as f64;
            let mut out = [0.0; LETTER * LETTER];
            for (i, out) in out.iter_mut().enumerate() {
                let (u, v) = ((i % LETTER) as f64 + 0.5 - LETTER as f64 / 2.0, (i / LETTER) as f64 + 0.5 - LETTER as f64 / 2.0);
                let mut sum = 0.0;
                for (du, dv) in [(-0.25, -0.25), (0.25, -0.25), (-0.25, 0.25), (0.25, 0.25)] {
                    sum += ink.at(cx + (u + du) * step - 0.5, cy + (v + dv) * step - 0.5).unwrap_or(0.0);
                }
                *out = (sum / 4.0 / 0.6).min(1.0);
            }
            out
        })
        .collect()
}

/// What was learned from words in 22 scripts and 40 typefaces, right way up and overturned (tools/upright.py): a scale, 48
/// limits, 48 weights, and for each of the 48 the weights of the pixels in one byte each.
static LEARNED: &[u8] = include_bytes!("upright.bin");
const FEATURES: usize = 48;

/// Below 0 the letters stand on their heads, above it they stand right; how sure that is, in standard deviations of
/// letters that say nothing. The second: the share of letters that stand right.
fn upright(letters: &[[f32; LETTER * LETTER]]) -> (f64, f64) {
    let float = |i: usize| LEARNED.as_chunks::<4>().0.get(i).map_or(0.0, |b| f32::from_le_bytes(*b));
    let scale = float(0);
    let weights = &LEARNED[4 + FEATURES * 8..];
    let (mut sum, mut square, mut right) = (0.0_f64, 0.0_f64, 0);
    for letter in letters {
        let mut says = 0.0;
        for (f, w) in weights.chunks_exact(LETTER * LETTER).enumerate() {
            let (mut on, mut over) = (0.0_f32, 0.0_f32);
            for ((a, b), w) in letter.iter().zip(letter.iter().rev()).zip(w) {
                let w = f32::from(w.cast_signed());
                on += a * w;
                over += b * w;
            }
            let limit = float(1 + f);
            says += ((on * scale + limit).tanh() - (over * scale + limit).tanh()) * float(1 + FEATURES + f);
        }
        let says = f64::from(says.clamp(-3.0, 3.0));
        sum += says;
        square += says * says;
        right += usize::from(says > 0.0);
    }
    if square > 0.0 { (sum / square.sqrt(), right as f64 / letters.len() as f64) } else { (0.0, 0.5) }
}

// ---- the light ----

const CELL: usize = 24;

/// The paper's colour at each cell of a page.
struct Paper {
    w: usize,
    h: usize,
    /// Red, green, blue.
    cells: Vec<[f32; 3]>,
    /// Share of cells whose paper was seen; the others take their neighbours'.
    seen: f64,
}

/// `unseen`: pixels that were not in the photo, or empty when all were.
fn paper(width: usize, height: usize, rgb: &[u8], unseen: &[bool]) -> Paper {
    let (w, h) = (width.div_ceil(CELL), height.div_ceil(CELL));
    let mut cells = vec![[0.0_f32; 3]; w * h];
    let mut light = vec![0.0_f32; w * h];
    for cy in 0..h {
        for cx in 0..w {
            // The colour that most of the lightest half has: by how often each light comes, in steps of 4.
            let mut count = [0_u32; 64];
            let mut sums = [[0_u32; 3]; 64];
            for y in (cy * CELL..((cy + 1) * CELL).min(height)).step_by(2) {
                let from = y * width + cx * CELL;
                for (i, px) in rgb[from * 3..(y * width + ((cx + 1) * CELL).min(width)) * 3].as_chunks::<3>().0.iter().enumerate() {
                    if unseen.get(from + i) == Some(&true) {
                        continue;
                    }
                    let l = (u32::from(px[0]) * 77 + u32::from(px[1]) * 150 + u32::from(px[2]) * 29) >> 10;
                    let l = (l as usize).min(63);
                    count[l] += 1;
                    for (s, &v) in sums[l].iter_mut().zip(px) {
                        *s += u32::from(v);
                    }
                }
            }
            let all: u32 = count.iter().sum();
            let mut top = 0;
            let mut at = 63;
            while at > 0 && top + count[at] < all.div_ceil(5) {
                top += count[at];
                at -= 1;
            }
            let (mut n, mut sum) = (0, [0_u32; 3]);
            for l in at.saturating_sub(1)..(at + 2).min(64) {
                n += count[l];
                for (s, v) in sum.iter_mut().zip(sums[l]) {
                    *s += v;
                }
            }
            let c = sum.map(|v| v as f32 / n.max(1) as f32);
            cells[cy * w + cx] = c;
            light[cy * w + cx] = c[0] * 0.299 + c[1] * 0.587 + c[2] * 0.114;
        }
    }
    let typical = percentile(&mut light.clone(), 0.8).max(1.0);
    // A cell under a picture or a coloured field is darker than the paper beside it by more than light does from one to
    // the next: paper spreads from the lightest cells as long as the light changes slowly.
    let mut held = vec![false; w * h];
    let mut waiting: Vec<usize> = (0..w * h).filter(|&i| light[i] >= typical * 0.97).collect();
    for &i in &waiting {
        held[i] = true;
    }
    while let Some(i) = waiting.pop() {
        let (x, y) = (i % w, i / w);
        let mut near = |j: usize| {
            if !held[j] && light[j] >= light[i] * 0.93 && light[j] >= typical * 0.35 {
                held[j] = true;
                waiting.push(j);
            }
        };
        if x > 0 {
            near(i - 1);
        }
        if x + 1 < w {
            near(i + 1);
        }
        if y > 0 {
            near(i - w);
        }
        if y + 1 < h {
            near(i + w);
        }
    }
    let seen = held.iter().filter(|&&s| s).count() as f64 / held.len() as f64;
    // The rest from what is around it, nearest first.
    let mut ring: Vec<usize> = (0..w * h).filter(|&i| held[i]).collect();
    while !ring.is_empty() && held.iter().any(|s| !s) {
        let mut next: Vec<(usize, [f32; 3])> = Vec::new();
        for i in 0..w * h {
            if held[i] {
                continue;
            }
            let (x, y) = (i % w, i / w);
            let mut sum = [0.0_f32; 3];
            let mut n = 0.0;
            for yy in y.saturating_sub(1)..(y + 2).min(h) {
                for xx in x.saturating_sub(1)..(x + 2).min(w) {
                    if held[yy * w + xx] {
                        n += 1.0;
                        for (s, v) in sum.iter_mut().zip(cells[yy * w + xx]) {
                            *s += v;
                        }
                    }
                }
            }
            if n > 0.0 {
                next.push((i, sum.map(|s| s / n)));
            }
        }
        ring = next.iter().map(|n| n.0).collect();
        for (i, c) in next {
            cells[i] = c;
            held[i] = true;
        }
    }
    // Smooth, so that no edge of a cell shows.
    for channel in 0..3 {
        let one = Gray { w, h, px: cells.iter().map(|c| c[channel]).collect() }.blurred(1);
        for (c, v) in cells.iter_mut().zip(one.px) {
            c[channel] = v;
        }
    }
    Paper { w, h, cells, seen }
}

/// Paper white, ink dark, colours as they are, in place.
fn lit(width: usize, height: usize, rgb: &mut [u8], paper: &Paper) {
    // What the paper is taken for: everything lighter than this share of it is white.
    const WHITE: f32 = 0.93;
    let mut whole = [0.0_f32; 3];
    for c in &paper.cells {
        for (s, v) in whole.iter_mut().zip(c) {
            *s += v / paper.cells.len() as f32;
        }
    }
    let most = whole[0].max(whole[1]).max(whole[2]).max(1.0);
    let least = whole[0].min(whole[1]).min(whole[2]);
    // Coloured paper stays coloured: only its light is evened out.
    let tint = if (most - least) / most > 0.3 { whole.map(|v| v / most) } else { [1.0; 3] };
    for y in 0..height {
        let gy = ((y as f32 + 0.5) / CELL as f32 - 0.5).clamp(0.0, (paper.h - 1) as f32);
        let y0 = gy as usize;
        let y1 = (y0 + 1).min(paper.h - 1);
        let fy = gy - y0 as f32;
        let row = &mut rgb[y * width * 3..(y + 1) * width * 3];
        for cx in 0..paper.w {
            // Between the middles of two cells the paper changes evenly.
            let (from, to) = (cx * CELL + CELL / 2, ((cx + 1) * CELL + CELL / 2).min(width));
            let from = if cx == 0 { 0 } else { from };
            let next = (cx + 1).min(paper.w - 1);
            let mix = |c: usize| {
                let (a, b) = (paper.cells[y0 * paper.w + c], paper.cells[y1 * paper.w + c]);
                [a[0] + (b[0] - a[0]) * fy, a[1] + (b[1] - a[1]) * fy, a[2] + (b[2] - a[2]) * fy]
            };
            let (a, b) = (mix(cx), mix(next));
            for x in from..to {
                let fx = ((x as f32 + 0.5) / CELL as f32 - 0.5 - cx as f32).clamp(0.0, 1.0);
                for c in 0..3 {
                    let paper = (a[c] + (b[c] - a[c]) * fx).max(24.0) * WHITE;
                    let v = f32::from(row[x * 3 + c]) / paper;
                    // A little more contrast in the dark: ink that was gray under a lamp.
                    let v = if v >= 1.0 { 1.0 } else { v * (0.72 + 0.28 * v * v) };
                    row[x * 3 + c] = (v * tint[c] * 255.0) as u8;
                }
            }
        }
    }
}

// ---- all of it ----

/// The sheet that `m` takes to the picture `light`, `long` pixels along its longer side, and how many of its pixels have
/// little colour.
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn from_above(light: &Gray, color: &[f32], m: &Map, ratio: f64, long: usize, spread: f64) -> (Gray, usize) {
    let (w, h) = if ratio > 1.0 { (long, (long as f64 / ratio) as usize) } else { ((long as f64 * ratio) as usize, long) };
    let mut flat = Gray { w, h, px: Vec::with_capacity(w * h) };
    let mut plain = 0;
    let (right, low) = ((light.w - 1) as f64, (light.h - 1) as f64);
    for y in 0..h {
        for x in 0..w {
            let (sx, sy) = go(m, (x as f64 + 0.5) / w as f64, (y as f64 + 0.5) / h as f64);
            let (sx, sy) = ((sx - 0.5).clamp(0.0, right), (sy - 0.5).clamp(0.0, low));
            let v = if spread > 0.0 {
                let at = |dx: f64, dy: f64| light.at((sx + dx).clamp(0.0, right), (sy + dy).clamp(0.0, low)).unwrap_or(255.0);
                (at(-spread, -spread) + at(spread, -spread) + at(-spread, spread) + at(spread, spread)) / 4.0
            } else {
                light.at(sx, sy).unwrap_or(255.0)
            };
            flat.px.push(v);
            plain += usize::from(color[sy as usize * light.w + sx as usize] < 60.0);
        }
    }
    (flat, plain)
}

/// The letters on a picture of an upright page as [`look`] sees them, for `tools/upright.py`, which learns from them.
#[must_use]
pub fn letters_on(photo: &Photo<'_>) -> Vec<[f32; LETTER * LETTER]> {
    let (light, color, _) = small(photo, FINE);
    let (w, h) = (light.w as f64, light.h as f64);
    let fine = ink(&from_above(&light, &color, &map(&[(0.0, 0.0), (w, 0.0), (w, h), (0.0, h)]), w / h, FINE, 0.0).0);
    letters(&fine.px, fine.w, fine.h)
}

/// What a picture needs to become a page.
#[must_use]
pub fn look(photo: &Photo<'_>) -> Look {
    let none = Look { sheet: None, lean: 0.0, turns: 0, paper: false, shade: 0.0 };
    if photo.width < 64 || photo.height < 64 || photo.rgb.len() != photo.width * photo.height * 3 {
        return none;
    }
    let (light, color, scale) = small(photo, FINE);
    let (half, half_color, half_scale) = small(photo, WORK / 2);
    let found = sheet(&steps(&half.blurred(1)), &half, &half_color).map(|q| q.map(|p| ((p.0 + 0.5) / half_scale, (p.1 + 0.5) / half_scale)));
    let whole = found.unwrap_or([(0.0, 0.0), (photo.width as f64, 0.0), (photo.width as f64, photo.height as f64), (0.0, photo.height as f64)]);
    // The sheet as it lies, looked at from above.
    let ratio = found.map_or(photo.width as f64 / photo.height as f64, |q| shape(&q, (photo.width as f64, photo.height as f64)));
    let m = map(&whole.map(|p| (p.0 * scale, p.1 * scale)));
    let above = |long: usize, spread: f64| from_above(&light, &color, &m, ratio, long, spread);
    let (flat, plain) = above(WORK, 0.4);
    let (w, h) = (flat.w, flat.h);
    let dark = ink(&flat);
    let (across, cs, cc) = lean(&strips(&dark));
    let turned = dark.turned();
    let (down, ds, dc) = lean(&strips(&turned));
    // Rows add up more ink where they are longer.
    let (cs, ds) = (cs / (w * w * h) as f64, ds / (h * h * w) as f64);
    // Lines of text add up along one side, and only when they are seen straight.
    let sideways = ds / cs.max(1e-12) * (dc / cc.max(1e-6)).sqrt() > 1.6 && dc > 5.0;
    let (degrees, clear) = if sideways { (down, dc) } else { (across, cc) };
    let mut turns = u8::from(sideways);
    let mut degrees = if clear > 1.6 && (sideways || cs / ds.max(1e-12) * (cc / dc.max(1e-6)).sqrt() > 1.2) && degrees.abs() < MOST_LEAN - 0.3 { degrees } else { 0.0 };
    // Each letter says which way it stands.
    let fine = ink(&above(FINE, 0.0).0);
    let fine = if sideways { fine.turned() } else { fine };
    let said = letters(&fine.px, fine.w, fine.h);
    let (sure, share) = upright(&said);
    if said.len() < 40 {
        turns = 0;
        if sideways || said.len() < 15 {
            degrees = 0.0;
        }
    }
    if sure < -7.0 && share < 0.42 {
        turns += 2;
    }
    if degrees.abs() < LEAST_LEAN {
        degrees = 0.0;
    }
    // Paper: little ink and little colour.
    let empty = dark.px.iter().filter(|&&v| v == 0.0).count();
    let written = said.len() >= 15 && cc.max(dc) > 5.0;
    let paper = (found.is_some() || written) && empty * 100 >= dark.px.len() * 65 && plain * 100 >= flat.px.len() * 60 && {
        let mut all = flat.px.clone();
        percentile(&mut all, 0.7) > 80.0
    };
    if !paper {
        return Look { sheet: found, turns: 0, ..none };
    }
    // The paper between the letters: the lightest of each small part.
    let part = (w.max(h) / 40).max(4);
    let mut lightest = Vec::new();
    for y in (0..h).step_by(part) {
        for x in (0..w).step_by(part) {
            let mut all: Vec<f32> = (y..(y + part).min(h)).flat_map(|y| flat.px[y * w + x..y * w + (x + part).min(w)].iter().copied()).collect();
            lightest.push(percentile(&mut all, 0.9));
        }
    }
    let shade = f64::from(255.0 - percentile(&mut lightest, 0.2));
    Look { sheet: found, lean: degrees, turns, paper, shade }
}

impl Look {
    /// The page would come out as it went in.
    #[must_use]
    pub fn nothing(&self) -> bool {
        self.sheet.is_none() && self.lean == 0.0 && self.turns == 0 && self.shade < 6.0
    }
}

/// The way between the finished page and the photo.
pub struct Way {
    pub width: usize,
    pub height: usize,
    /// The sheet's own sides in pixels, before its quarter turns.
    side: (f64, f64),
    map: Map,
    back: Map,
    sin: f64,
    cos: f64,
    turns: u8,
    /// Turned about its middle, a sheet that was cut out shows what lay beside it at the corners.
    tilted: bool,
}

impl Way {
    /// `size`: of the photo; `long`: pixels of the page's longer side at the most.
    #[must_use]
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    pub fn new(size: (usize, usize), look: &Look, long: usize) -> Self {
        let (pw, ph) = (size.0 as f64, size.1 as f64);
        let q = look.sheet.unwrap_or([(0.0, 0.0), (pw, 0.0), (pw, ph), (0.0, ph)]);
        let side = |a: Point, b: Point| (a.0 - b.0).hypot(a.1 - b.1);
        let ratio = if look.sheet.is_some() { papers(shape(&q, (pw, ph)), 0.05) } else { pw / ph };
        // As many pixels as the sheet had along its longer side.
        let (across, down) = (side(q[0], q[1]).max(side(q[3], q[2])), side(q[0], q[3]).max(side(q[1], q[2])));
        let most = across.max(down).min(long as f64);
        let (w, h) = if ratio > 1.0 { (most, most / ratio) } else { (most * ratio, most) };
        let (w, h) = (w.round().max(1.0), h.round().max(1.0));
        let (width, height) = if look.turns % 2 == 1 { (h as usize, w as usize) } else { (w as usize, h as usize) };
        let (sin, cos) = look.lean.to_radians().sin_cos();
        let map = map(&q);
        Self { width, height, side: (w, h), map, back: inverse(&map), sin, cos, turns: look.turns, tilted: look.sheet.is_some() && look.lean != 0.0 }
    }

    /// Where a place on the page is in the photo.
    fn back(&self, x: f64, y: f64) -> Point {
        let (fx, fy) = (self.width as f64, self.height as f64);
        let (x, y) = if self.turns >= 2 { (fx - x, fy - y) } else { (x, y) };
        // The lean was seen on the sheet turned by the odd quarter, about its middle.
        let (dx, dy) = (x - fx / 2.0, y - fy / 2.0);
        let (x, y) = (dx * self.cos - dy * self.sin + fx / 2.0, dx * self.sin + dy * self.cos + fy / 2.0);
        let (x, y) = if self.turns % 2 == 1 { (y, fx - x) } else { (x, y) };
        go(&self.map, x / self.side.0, y / self.side.1)
    }

    /// Where a place in the photo is on the page.
    #[must_use]
    pub fn onto(&self, x: f64, y: f64) -> Point {
        let (fx, fy) = (self.width as f64, self.height as f64);
        let (u, v) = go(&self.back, x, y);
        let (x, y) = (u * self.side.0, v * self.side.1);
        let (x, y) = if self.turns % 2 == 1 { (fx - y, x) } else { (x, y) };
        let (dx, dy) = (x - fx / 2.0, y - fy / 2.0);
        let (x, y) = (dx * self.cos + dy * self.sin + fx / 2.0, dy * self.cos - dx * self.sin + fy / 2.0);
        if self.turns >= 2 { (fx - x, fy - y) } else { (x, y) }
    }

    fn on_sheet(&self, x: f64, y: f64) -> bool {
        let (w, h) = (self.width as f64 / 2.0, self.height as f64 / 2.0);
        let (dx, dy) = (x - w, y - h);
        // A hair less: at the cut edge a pixel is half table.
        let less = w.max(h) * 0.01;
        !self.tilted || ((dx * self.cos - dy * self.sin).abs() <= w - less && (dx * self.sin + dy * self.cos).abs() <= h - less)
    }
}

/// The photo as a page: cut out, straight, upright and evenly lit, by what [`look`] saw.
#[must_use]
#[allow(clippy::cast_possible_truncation)]
pub fn make(photo: &Photo<'_>, look: &Look, long: usize) -> Sheet {
    let way = Way::new((photo.width, photo.height), look, long);
    let (ow, oh) = (way.width, way.height);
    let (mut rgb, unseen) = sampled(photo, ow, oh, &way);
    if look.paper {
        let paper = paper(ow, oh, &rgb, &unseen);
        if paper.seen > 0.3 {
            lit(ow, oh, &mut rgb, &paper);
            if look.sheet.is_some() {
                rims(ow, oh, &mut rgb);
            }
        }
    }
    let gray = !colorful(ow, oh, &rgb);
    if gray {
        rgb = rgb.as_chunks::<3>().0.iter().map(|p| ((u32::from(p[0]) * 77 + u32::from(p[1]) * 150 + u32::from(p[2]) * 29) >> 8) as u8).collect();
    }
    Sheet { width: ow, height: oh, pixels: rgb, gray }
}

/// Takes away what is left of the table beside the sheet: dark from the page's edge inward that ends within a hair. A
/// picture that goes up to the edge does not end there.
fn rims(w: usize, h: usize, rgb: &mut [u8]) {
    let wide = (w.max(h) / 90).max(3);
    let mut side = |count: usize, long: usize, at: &dyn Fn(usize, usize) -> usize| {
        for i in 0..count {
            let clear = |rgb: &[u8], k: usize| rgb[at(i, k) * 3..at(i, k) * 3 + 3].iter().all(|&v| v > 235);
            let Some(end) = (0..wide.min(long)).find(|&k| clear(rgb, k)) else { continue };
            for k in 0..end {
                rgb[at(i, k) * 3..at(i, k) * 3 + 3].fill(255);
            }
        }
    };
    side(h, w, &|y, k| y * w + k);
    side(h, w, &|y, k| y * w + w - 1 - k);
    side(w, h, &|x, k| k * w + x);
    side(w, h, &|x, k| (h - 1 - k) * w + x);
}

/// Whether there is colour on the page. Scanners and cameras leave coloured fringes beside black letters, which are gone
/// in the mean of a few pixels; what is left of the table at the page's edges does not count.
fn colorful(w: usize, h: usize, rgb: &[u8]) -> bool {
    const SIDE: usize = 8;
    let (rim_x, rim_y) = (w / 50, h / 50);
    let (mut colored, mut all) = (0, 0);
    for y in (rim_y..h.saturating_sub(rim_y + SIDE)).step_by(SIDE) {
        for x in (rim_x..w.saturating_sub(rim_x + SIDE)).step_by(SIDE) {
            let mut sum = [0_u32; 3];
            for row in y..y + SIDE {
                for p in rgb[(row * w + x) * 3..(row * w + x + SIDE) * 3].as_chunks::<3>().0 {
                    for (s, v) in sum.iter_mut().zip(p) {
                        *s += u32::from(*v);
                    }
                }
            }
            all += 1;
            colored += usize::from(sum[0].max(sum[1]).max(sum[2]) - sum[0].min(sum[1]).min(sum[2]) > 24 * (SIDE * SIDE) as u32);
        }
    }
    colored * 2000 > all
}

/// The picture seen by its `way`; each pixel from as many as it covers. What the picture does not show
/// is white, and told.
fn sampled(photo: &Photo<'_>, w: usize, h: usize, way: &Way) -> (Vec<u8>, Vec<bool>) {
    let mut unseen = Vec::new();
    let mut out = vec![255_u8; w * h * 3];
    let (pw, ph) = (photo.width, photo.height);
    // Places between two of these are taken evenly from them: the way over the page is almost straight on so few.
    const RUN: usize = 16;
    for y in 0..h {
        let fy = y as f64 + 0.5;
        for from in (0..w).step_by(RUN) {
            let to = (from + RUN).min(w);
            let a = way.back(from as f64 + 0.5, fy);
            let b = way.back(to as f64 + 0.5, fy);
            let low = way.back(from as f64 + 0.5, fy + 1.0);
            let n = (to - from) as f64;
            let (sx, sy) = ((b.0 - a.0) / n, (b.1 - a.1) / n);
            // How many pixels of the photo one of the page covers.
            let dense = sx.hypot(sy).max((low.0 - a.0).hypot(low.1 - a.1));
            let taps = dense.round().clamp(1.0, 6.0) as usize;
            for x in from..to {
                let t = (x - from) as f64;
                let (cx, cy) = (a.0 + sx * t, a.1 + sy * t);
                if cx < -1.0 || cy < -1.0 || cx > pw as f64 + 1.0 || cy > ph as f64 + 1.0 || !way.on_sheet(x as f64 + 0.5, fy) {
                    if unseen.is_empty() {
                        unseen.resize(w * h, false);
                    }
                    unseen[y * w + x] = true;
                    continue; // nothing was seen there: paper
                }
                let mut sum = [0_u32; 3];
                for j in 0..taps {
                    for i in 0..taps {
                        let (di, dj) = ((i as f64 + 0.5) / taps as f64 - 0.5, (j as f64 + 0.5) / taps as f64 - 0.5);
                        let px = (cx + di * sx + dj * (low.0 - a.0) - 0.5).clamp(0.0, (pw - 1) as f64);
                        let py = (cy + di * sy + dj * (low.1 - a.1) - 0.5).clamp(0.0, (ph - 1) as f64);
                        let (x0, y0) = (px as usize, py as usize);
                        let (x1, y1) = ((x0 + 1).min(pw - 1), (y0 + 1).min(ph - 1));
                        let (fx, fy) = (((px - x0 as f64) * 256.0) as u32, ((py - y0 as f64) * 256.0) as u32);
                        for (c, s) in sum.iter_mut().enumerate() {
                            let v = |x: usize, y: usize| u32::from(photo.rgb[(y * pw + x) * 3 + c]);
                            *s += (v(x0, y0) * (256 - fx) + v(x1, y0) * fx) * (256 - fy) + (v(x0, y1) * (256 - fx) + v(x1, y1) * fx) * fy;
                        }
                    }
                }
                let many = (taps * taps) as u32;
                for (c, s) in sum.iter().enumerate() {
                    out[(y * w + x) * 3 + c] = (((s / many) + 32768) >> 16).min(255) as u8;
                }
            }
        }
    }
    (out, unseen)
}
