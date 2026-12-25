//! Text detection: the input of the detector and the DB post-processing of its probability map.

use crate::geom::{Point, Quad, dist};
use crate::picture::Picture;

/// The longer side the detector sees at most; a larger picture is scaled down for it.
pub const LONGEST: usize = 1920;
const SHORTEST: usize = 64;
// The settings the detector was published with (its inference.yml).
const THRESHOLD: f32 = 0.2;
const BOX_THRESHOLD: f32 = 0.4;
const UNCLIP: f32 = 1.4;
const MIN_SIDE: f32 = 3.0;
const MOST_BOXES: usize = 3000;
const MEAN: [f32; 3] = [0.485, 0.456, 0.406];
const STD: [f32; 3] = [0.229, 0.224, 0.225];

pub struct Input {
    pub width: usize,
    pub height: usize,
    /// Three planes of `height` rows.
    pub data: Vec<f32>,
}

/// Each side of the detector's input, a multiple of 32.
pub fn input_size(width: usize, height: usize) -> (usize, usize) {
    let (longest, shortest) = (width.max(height), width.min(height));
    let mut ratio = if shortest < SHORTEST { SHORTEST as f32 / shortest as f32 } else { 1.0 };
    if longest as f32 * ratio > LONGEST as f32 {
        ratio = LONGEST as f32 / longest as f32;
    }
    let side = |v: usize| ((((v as f32 * ratio) / 32.0).round_ties_even() as usize) * 32).max(32);
    (side(width), side(height))
}

pub fn input(picture: &Picture) -> Input {
    let (width, height) = input_size(picture.width, picture.height);
    let resized = picture.resize(width, height);
    let mut data = vec![0.0; 3 * width * height];
    for (c, plane) in data.chunks_exact_mut(width * height).enumerate() {
        let (scale, offset) = (1.0 / (255.0 * STD[c]), MEAN[c] / STD[c]);
        for (out, pixel) in plane.iter_mut().zip(resized.data.as_chunks::<3>().0) {
            *out = f32::from(pixel[c]) * scale - offset;
        }
    }
    Input { width, height, data }
}

fn cross(o: Point, a: Point, b: Point) -> f32 {
    (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
}

fn hull(mut points: Vec<Point>) -> Vec<Point> {
    points.sort_unstable_by(|a, b| a[0].total_cmp(&b[0]).then(a[1].total_cmp(&b[1])));
    points.dedup();
    if points.len() < 3 {
        return points;
    }
    let mut out: Vec<Point> = Vec::with_capacity(points.len() * 2);
    for pass in 0..2 {
        let start = out.len();
        for i in 0..points.len() {
            let p = if pass == 0 { points[i] } else { points[points.len() - 1 - i] };
            while out.len() >= start + 2 && cross(out[out.len() - 2], out[out.len() - 1], p) <= 0.0 {
                out.pop();
            }
            out.push(p);
        }
        out.pop();
    }
    out
}

/// The smallest rectangle around a region, at any angle.
#[derive(Clone, Copy)]
struct Rect {
    centre: Point,
    axis: Point,
    half: [f32; 2],
}

impl Rect {
    fn smallest(hull: &[Point]) -> Self {
        let mut best = Rect { centre: hull[0], axis: [1.0, 0.0], half: [0.0, 0.0] };
        let mut best_area = f32::INFINITY;
        for i in 0..hull.len() {
            let (a, b) = (hull[i], hull[(i + 1) % hull.len()]);
            let length = dist(a, b);
            if length == 0.0 {
                continue;
            }
            let axis = [(b[0] - a[0]) / length, (b[1] - a[1]) / length];
            let mut low = [f32::INFINITY; 2];
            let mut high = [f32::NEG_INFINITY; 2];
            for p in hull {
                let q = [p[0] * axis[0] + p[1] * axis[1], -p[0] * axis[1] + p[1] * axis[0]];
                for k in 0..2 {
                    low[k] = low[k].min(q[k]);
                    high[k] = high[k].max(q[k]);
                }
            }
            let area = (high[0] - low[0]) * (high[1] - low[1]);
            if area < best_area {
                best_area = area;
                let mid = [f32::midpoint(low[0], high[0]), f32::midpoint(low[1], high[1])];
                best = Rect {
                    centre: [mid[0] * axis[0] - mid[1] * axis[1], mid[0] * axis[1] + mid[1] * axis[0]],
                    axis,
                    half: [(high[0] - low[0]) / 2.0, (high[1] - low[1]) / 2.0],
                };
            }
        }
        best
    }

    /// Its corners, the top left first.
    fn quad(&self) -> Quad {
        let [ax, ay] = self.axis;
        let mut points = [[-1.0f32, -1.0], [1.0, -1.0], [1.0, 1.0], [-1.0, 1.0]].map(|[sx, sy]| {
            let (u, v) = (sx * self.half[0], sy * self.half[1]);
            [self.centre[0] + u * ax - v * ay, self.centre[1] + u * ay + v * ax]
        });
        points.sort_by(|a, b| a[0].total_cmp(&b[0]));
        let (first, fourth) = if points[1][1] > points[0][1] { (0, 1) } else { (1, 0) };
        let (second, third) = if points[3][1] > points[2][1] { (2, 3) } else { (3, 2) };
        [points[first], points[second], points[third], points[fourth]]
    }
}

/// Mean probability inside the convex quad.
fn score(map: &[f32], width: usize, height: usize, quad: &Quad) -> f32 {
    let ys = quad.map(|p| p[1]);
    let top = ys.iter().copied().fold(f32::INFINITY, f32::min).floor().max(0.0) as usize;
    let bottom = (ys.iter().copied().fold(f32::NEG_INFINITY, f32::max).ceil() as usize).min(height - 1);
    let (mut sum, mut count) = (0.0f32, 0usize);
    for y in top..=bottom {
        let fy = y as f32;
        let (mut low, mut high) = (f32::INFINITY, f32::NEG_INFINITY);
        for i in 0..4 {
            let (a, b) = (quad[i], quad[(i + 1) % 4]);
            if fy < a[1].min(b[1]) - 0.5 || fy > a[1].max(b[1]) + 0.5 {
                continue;
            }
            if (b[1] - a[1]).abs() < 1e-3 {
                low = low.min(a[0].min(b[0]));
                high = high.max(a[0].max(b[0]));
            } else {
                let t = ((fy - a[1]) / (b[1] - a[1])).clamp(0.0, 1.0);
                let x = a[0] + (b[0] - a[0]) * t;
                low = low.min(x);
                high = high.max(x);
            }
        }
        if low > high {
            continue;
        }
        let from = low.round().max(0.0) as usize;
        let to = (high.round().max(0.0) as usize).min(width - 1);
        if from > to {
            continue;
        }
        sum += map[y * width + from..=y * width + to].iter().sum::<f32>();
        count += to - from + 1;
    }
    if count == 0 { 0.0 } else { sum / count as f32 }
}

/// The text boxes of a `width` x `height` probability map, in the pixels of a `picture` of that size.
pub fn boxes(map: &[f32], width: usize, height: usize, picture: (usize, usize)) -> Vec<Quad> {
    let mut seen = vec![false; width * height];
    let mut stack = Vec::new();
    let mut found = Vec::new();
    for start in 0..width * height {
        if seen[start] || map[start] <= THRESHOLD {
            continue;
        }
        seen[start] = true;
        stack.push(start);
        let mut edge = Vec::new();
        while let Some(at) = stack.pop() {
            let (x, y) = (at % width, at / width);
            let on = |x: usize, y: usize| map[y * width + x] > THRESHOLD;
            let border = x == 0 || y == 0 || x + 1 == width || y + 1 == height;
            if border || !on(x - 1, y) || !on(x + 1, y) || !on(x, y - 1) || !on(x, y + 1) {
                edge.push([x as f32, y as f32]);
            }
            for ny in y.saturating_sub(1)..=(y + 1).min(height - 1) {
                for nx in x.saturating_sub(1)..=(x + 1).min(width - 1) {
                    let next = ny * width + nx;
                    if !seen[next] && map[next] > THRESHOLD {
                        seen[next] = true;
                        stack.push(next);
                    }
                }
            }
        }
        let rect = Rect::smallest(&hull(edge));
        let [w, h] = rect.half.map(|v| v * 2.0);
        if w.min(h) < MIN_SIDE || score(map, width, height, &rect.quad()) < BOX_THRESHOLD {
            continue;
        }
        // Offsetting a rectangle by d and taking the smallest enclosing rectangle grows each side by 2d.
        let grow = w * h * UNCLIP / (2.0 * (w + h));
        let grown = Rect { half: rect.half.map(|v| v + grow), ..rect };
        if grown.half[0].min(grown.half[1]) * 2.0 < MIN_SIDE + 2.0 {
            continue;
        }
        found.push(grown.quad().map(|p| {
            [
                (p[0] / width as f32 * picture.0 as f32).round().clamp(0.0, picture.0 as f32),
                (p[1] / height as f32 * picture.1 as f32).round().clamp(0.0, picture.1 as f32),
            ]
        }));
        if found.len() == MOST_BOXES {
            break;
        }
    }
    found
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::geom::bounds;

    #[test]
    fn a_large_picture_is_scaled_for_the_detector_and_a_tiny_one_is_enlarged() {
        assert_eq!(input_size(1920, 1080), (1920, 1088));
        assert_eq!(input_size(4000, 3000), (1920, 1440));
        assert_eq!(input_size(300, 20), (960, 64));
    }

    #[test]
    fn each_region_of_the_map_is_a_box_grown_to_the_text_it_marks() {
        let (width, height) = (200, 100);
        let mut map = vec![0.0; width * height];
        let mut fill = |x0: usize, y0: usize, x1: usize, y1: usize, value: f32| {
            for y in y0..=y1 {
                map[y * width + x0..=y * width + x1].fill(value);
            }
        };
        fill(20, 20, 119, 29, 0.9);
        fill(20, 60, 59, 69, 0.9);
        // Too faint, and too thin.
        fill(100, 60, 150, 69, 0.3);
        fill(10, 90, 60, 91, 0.9);
        let found = boxes(&map, width, height, (400, 200));
        assert_eq!(found.len(), 2);
        let [left, top, right, bottom] = bounds(&found[0]);
        // Twice the map's pixels, and grown past the marked region on every side.
        assert!(left < 40.0 && top < 40.0 && right > 238.0 && bottom > 58.0, "{:?}", found[0]);
        assert!(left > 20.0 && bottom < 75.0, "{:?}", found[0]);
    }
}
