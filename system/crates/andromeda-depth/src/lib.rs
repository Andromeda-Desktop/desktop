//! Finds what stands in front in a wallpaper: the picture's model input, and the mask from the model's depth.

#![allow(clippy::cast_precision_loss, clippy::cast_possible_truncation, clippy::cast_sign_loss)]

use anyhow::{Context, Result, ensure};
use std::io::Read;

const MAGIC: &[u8; 4] = b"ADP1";
const MIN_SIDE: usize = 32;
const MAX_SIDE: usize = 2560;
const MODEL_LONG_SIDE: usize = 518;
const MODEL_PATCH: usize = 14;
const MEAN: [f32; 3] = [0.485, 0.456, 0.406];
const DEVIATION: [f32; 3] = [0.229, 0.224, 0.225];

/// Share of the picture taken as the farthest plane.
const FAR_SHARE: f32 = 0.02;
/// The foreground starts at the nearest of these depths above that plane whose outline is an edge in the depth, not a
/// slope: the sky's first, then those of a scene with a wall or a floor behind its subject. Full `NEAR_RAMP` later.
const NEAR_FIRST: f32 = 0.055;
const NEAR_STEP: f32 = 0.025;
const NEAR_STEPS: usize = 28;
const NEAR_RAMP: f32 = 0.05;
/// An outline is an edge when the depth jumps by this much of the scene over `EDGE_REACH` model pixels, and by this
/// share of the sharpest outline's jump.
const EDGE_JUMP: f32 = 0.08;
const EDGE_SHARE: f32 = 0.6;
const EDGE_REACH: usize = 4;
/// Less of the picture in front is a speck, more leaves nothing behind it for a clock.
const FRONT_SHARE: std::ops::RangeInclusive<f32> = 0.005..=0.85;
/// Guided filter that moves the coarse edge onto the picture's own edge.
const GUIDE_RADIUS: usize = 6;
const GUIDE_EPSILON: f32 = 1e-4;
const EDGE_LOW: f32 = 0.15;
const EDGE_HIGH: f32 = 0.85;

pub struct Picture {
    pub width: usize,
    pub height: usize,
    rgb: Vec<u8>,
}

impl Picture {
    pub fn read(input: &mut impl Read) -> Result<Self> {
        let mut magic = [0; 4];
        let mut sides = [[0; 4]; 2];
        input.read_exact(&mut magic).context("read header")?;
        ensure!(&magic == MAGIC, "not a picture");
        for side in &mut sides {
            input.read_exact(side).context("read header")?;
        }
        let [width, height] = sides.map(|side| u32::from_le_bytes(side) as usize);
        for side in [width, height] {
            ensure!((MIN_SIDE..=MAX_SIDE).contains(&side), "unsupported size {width}x{height}");
        }
        let mut rgb = vec![0; width * height * 3];
        input.read_exact(&mut rgb).context("read pixels")?;
        Ok(Self { width, height, rgb })
    }

    /// The picture at `w` x `h` as the model reads it: planes R, G, B, each pixel the mean of the area it covers.
    pub fn normalized(&self, w: usize, h: usize) -> Vec<f32> {
        let mut planes = vec![0.0; 3 * w * h];
        for y in 0..h {
            let rows = span(y, h, self.height);
            for x in 0..w {
                let columns = span(x, w, self.width);
                let mut sum = [0_u32; 3];
                for row in rows.clone() {
                    for pixel in self.rgb[(row * self.width + columns.start) * 3..(row * self.width + columns.end) * 3]
                        .as_chunks::<3>()
                        .0
                    {
                        for (total, &value) in sum.iter_mut().zip(pixel) {
                            *total += u32::from(value);
                        }
                    }
                }
                let count = (rows.len() * columns.len()) as f32 * 255.0;
                for channel in 0..3 {
                    planes[channel * w * h + y * w + x] =
                        (sum[channel] as f32 / count - MEAN[channel]) / DEVIATION[channel];
                }
            }
        }
        planes
    }

    fn luma(&self) -> Vec<f32> {
        self.rgb
            .as_chunks::<3>()
            .0
            .iter()
            .map(|&[r, g, b]| (0.299 * f32::from(r) + 0.587 * f32::from(g) + 0.114 * f32::from(b)) / 255.0)
            .collect()
    }
}

/// The source pixels that target pixel `i` of `target` covers; at least one.
fn span(i: usize, target: usize, source: usize) -> std::ops::Range<usize> {
    let start = i * source / target;
    start..((i + 1) * source / target).max(start + 1)
}

/// The model's input size: the picture's shape with a long side of 518, both sides whole patches.
pub fn model_size(width: usize, height: usize) -> (usize, usize) {
    let long = width.max(height);
    let side = |s: usize| ((s * MODEL_LONG_SIDE + long * MODEL_PATCH / 2) / (long * MODEL_PATCH)).max(1) * MODEL_PATCH;
    (side(width), side(height))
}

/// The mask for `depth` (model size, larger = nearer) at the picture's size.
pub fn foreground(picture: &Picture, depth: &[f32]) -> Vec<u8> {
    let (w, h) = (picture.width, picture.height);
    let mut sorted = depth.to_vec();
    sorted.sort_unstable_by(f32::total_cmp);
    let (Some(&low), Some(&high)) = (sorted.first(), sorted.last()) else { return vec![0; w * h] };
    let range = high - low;
    if !range.is_finite() || range <= f32::EPSILON {
        return vec![0; w * h];
    }
    let far = sorted[(sorted.len() as f32 * FAR_SHARE) as usize];
    let scene: Vec<f32> = depth.iter().map(|d| (d - far) / range).collect();
    let Some(split) = outline(&scene, model_size(w, h).0) else { return vec![0; w * h] };
    let near = |d: f32| (((d - far) / range - split) / NEAR_RAMP + 0.5).clamp(0.0, 1.0);

    let mut mask = enlarge(depth, model_size(w, h), (w, h));
    for value in &mut mask {
        *value = near(*value);
    }
    snap_to_edges(&picture.luma(), &mut mask, w);
    mask.iter().map(|v| (((v - EDGE_LOW) / (EDGE_HIGH - EDGE_LOW)).clamp(0.0, 1.0) * 255.0).round() as u8).collect()
}

/// The depth of `scene` that parts what stands in front from what lies behind; none where depth only slopes, as in a
/// pattern or a picture of the stars.
fn outline(scene: &[f32], w: usize) -> Option<f32> {
    let split = |step: usize| NEAR_FIRST + NEAR_STEP * step as f32;
    // How far the depth jumps across each split, summed, and how often.
    let mut jumps = [(0.0_f64, 0_u32); NEAR_STEPS];
    let mut pair = |a: f32, b: f32| {
        let (low, high) = (a.min(b), a.max(b));
        let first = ((low - NEAR_FIRST) / NEAR_STEP).ceil().max(0.0) as usize;
        for (step, (sum, count)) in jumps.iter_mut().enumerate().skip(first) {
            if split(step) >= high {
                break;
            }
            *sum += f64::from(high - low);
            *count += 1;
        }
    };
    for row in scene.chunks_exact(w) {
        row.iter().zip(row.iter().skip(EDGE_REACH)).for_each(|(&a, &b)| pair(a, b));
    }
    scene.iter().zip(scene.iter().skip(EDGE_REACH * w)).for_each(|(&a, &b)| pair(a, b));
    let jump = jumps.map(|(sum, count)| if count == 0 { 0.0 } else { (sum / f64::from(count)) as f32 });
    let sharp = jump.iter().fold(0.0_f32, |most, &j| most.max(j));
    (0..NEAR_STEPS).find_map(|step| {
        let front = scene.iter().filter(|&&d| d > split(step)).count() as f32 / scene.len() as f32;
        (jump[step] >= EDGE_JUMP.max(EDGE_SHARE * sharp) && FRONT_SHARE.contains(&front)).then(|| split(step))
    })
}

fn enlarge(from: &[f32], (fw, fh): (usize, usize), (w, h): (usize, usize)) -> Vec<f32> {
    let position = |i: usize, target: usize, source: usize| {
        let at = ((i as f32 + 0.5) * source as f32 / target as f32 - 0.5).clamp(0.0, (source - 1) as f32);
        let first = at as usize;
        (first, (first + 1).min(source - 1), at - first as f32)
    };
    let columns: Vec<_> = (0..w).map(|x| position(x, w, fw)).collect();
    let mut out = Vec::with_capacity(w * h);
    for y in 0..h {
        let (top, bottom, down) = position(y, h, fh);
        let (top, bottom) = (&from[top * fw..][..fw], &from[bottom * fw..][..fw]);
        out.extend(columns.iter().map(|&(left, right, across)| {
            let mix = |row: &[f32]| row[left] + (row[right] - row[left]) * across;
            mix(top) + (mix(bottom) - mix(top)) * down
        }));
    }
    out
}

/// Guided filter (He, Sun, Tang 2010) of `mask` with the picture as its guide.
fn snap_to_edges(guide: &[f32], mask: &mut [f32], w: usize) {
    let product = |a: &[f32], b: &[f32]| a.iter().zip(b).map(|(x, y)| x * y).collect::<Vec<_>>();
    let mean_guide = blur(guide.to_vec(), w);
    let mean_mask = blur(mask.to_vec(), w);
    let mut slope = blur(product(guide, mask), w);
    let variance = blur(product(guide, guide), w);
    for (i, a) in slope.iter_mut().enumerate() {
        *a = (*a - mean_guide[i] * mean_mask[i]) / (variance[i] - mean_guide[i] * mean_guide[i] + GUIDE_EPSILON);
    }
    drop(variance);
    let mut offset = mean_mask;
    for (i, b) in offset.iter_mut().enumerate() {
        *b -= slope[i] * mean_guide[i];
    }
    drop(mean_guide);
    let (slope, offset) = (blur(slope, w), blur(offset, w));
    for (i, value) in mask.iter_mut().enumerate() {
        *value = slope[i] * guide[i] + offset[i];
    }
}

/// Mean over a square of `GUIDE_RADIUS`; pixels past the border repeat the border.
fn blur(mut plane: Vec<f32>, w: usize) -> Vec<f32> {
    let h = plane.len() / w;
    let size = (2 * GUIDE_RADIUS + 1) as f64;
    let mut line = vec![0.0; w];
    for row in plane.chunks_exact_mut(w) {
        line.copy_from_slice(row);
        let at = |x: usize| f64::from(line[x.min(w - 1)]);
        let mut sum = at(0) * GUIDE_RADIUS as f64 + (0..=GUIDE_RADIUS).map(at).sum::<f64>();
        for (x, value) in row.iter_mut().enumerate() {
            *value = (sum / size) as f32;
            sum += at(x + GUIDE_RADIUS + 1) - at(x.saturating_sub(GUIDE_RADIUS));
        }
    }
    let source = plane.clone();
    let row = |y: usize| &source[y.min(h - 1) * w..][..w];
    let mut sums: Vec<f64> = row(0).iter().map(|&v| f64::from(v) * GUIDE_RADIUS as f64).collect();
    for y in 0..=GUIDE_RADIUS {
        for (sum, &v) in sums.iter_mut().zip(row(y)) {
            *sum += f64::from(v);
        }
    }
    for (y, out) in plane.chunks_exact_mut(w).enumerate() {
        let (enters, leaves) = (row(y + GUIDE_RADIUS + 1), row(y.saturating_sub(GUIDE_RADIUS)));
        for (x, value) in out.iter_mut().enumerate() {
            *value = (sums[x] / size) as f32;
            sums[x] += f64::from(enters[x]) - f64::from(leaves[x]);
        }
    }
    plane
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    fn stream(width: u32, height: u32, rgb: &[u8]) -> Vec<u8> {
        [MAGIC, &width.to_le_bytes()[..], &height.to_le_bytes()[..], rgb].concat()
    }

    /// Dark hill below `horizon`, bright sky above it.
    fn hill(width: usize, height: usize, horizon: usize) -> Picture {
        let rgb = (0..height).flat_map(|y| vec![if y < horizon { 230 } else { 40 }; width * 3]).collect::<Vec<u8>>();
        Picture::read(&mut stream(width as u32, height as u32, &rgb).as_slice()).unwrap()
    }

    #[test]
    fn a_header_that_lies_is_refused() {
        for bad in [
            stream(0, 100, &[]),
            stream(u32::MAX, u32::MAX, &[]),
            stream(64, 64, &[0; 64 * 64 * 3 - 1]),
            b"JPEG".to_vec(),
            vec![],
        ] {
            assert!(Picture::read(&mut bad.as_slice()).is_err());
        }
    }

    #[test]
    fn every_shape_gets_a_whole_number_of_patches() {
        for (w, h) in [(1920, 1200), (1080, 1920), (2560, 720), (2560, 32), (32, 32), (1366, 768)] {
            let (mw, mh) = model_size(w, h);
            assert!(mw % MODEL_PATCH == 0 && mh % MODEL_PATCH == 0 && mw.max(mh) == MODEL_LONG_SIDE && mw.min(mh) > 0);
            assert_eq!(hill(w, h, h / 2).normalized(mw, mh).len(), 3 * mw * mh);
        }
    }

    #[test]
    fn a_coarse_depth_edge_moves_onto_the_edge_in_the_picture() {
        let (w, h, horizon) = (960, 600, 301);
        let (mw, mh) = model_size(w, h);
        let coarse = horizon * mh / h + 1;
        let depth: Vec<f32> = (0..mh).flat_map(|y| vec![if y < coarse { 0.0 } else { 5.0 }; mw]).collect();
        let mask = foreground(&hill(w, h, horizon), &depth);
        assert_eq!(mask.len(), w * h);
        for x in [0, w / 2, w - 1] {
            assert!(mask[(horizon - 3) * w + x] < 40, "sky is in front: {}", mask[(horizon - 3) * w + x]);
            assert!(mask[(horizon + 3) * w + x] > 215, "hill is behind: {}", mask[(horizon + 3) * w + x]);
        }
    }

    #[test]
    fn a_subject_stands_in_front_of_the_floor_it_is_on() {
        let (w, h) = (560, 420);
        let (mw, mh) = model_size(w, h);
        // A room: a far corner, a floor that comes nearer, and a thing on it.
        let thing = |x: usize, y: usize| (mw / 3..mw / 2).contains(&x) && (mh / 4..mh * 3 / 4).contains(&y);
        let depth: Vec<f32> = (0..mw * mh)
            .map(|i| (i % mw, i / mw))
            .map(|(x, y)| if thing(x, y) { 1.0 } else { 0.5 * y as f32 / mh as f32 })
            .collect();
        let mask = foreground(&hill(w, h, h), &depth);
        assert!(mask[h / 2 * w + w * 5 / 12] > 215);
        assert!(mask[h / 4 * w + w / 8] < 40, "the wall is in front: {}", mask[h / 4 * w + w / 8]);
    }

    #[test]
    fn depth_that_only_slopes_has_no_foreground() {
        let (w, h) = (560, 420);
        let (mw, mh) = model_size(w, h);
        let depth: Vec<f32> =
            (0..mw * mh).map(|i| ((i % mw) as f32 / mw as f32).hypot((i / mw) as f32 / mh as f32)).collect();
        assert!(foreground(&hill(w, h, h / 2), &depth).iter().all(|&v| v == 0));
    }

    #[test]
    fn a_picture_without_depth_has_no_foreground() {
        let picture = hill(320, 200, 100);
        let (mw, mh) = model_size(320, 200);
        for flat in [1.0, f32::NAN, f32::INFINITY] {
            assert!(foreground(&picture, &vec![flat; mw * mh]).iter().all(|&v| v == 0));
        }
    }
}
