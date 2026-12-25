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

/// Share of the picture taken as the farthest plane, and the depth above it where the foreground starts and is full.
const FAR_SHARE: f32 = 0.02;
const NEAR_START: f32 = 0.03;
const NEAR_FULL: f32 = 0.08;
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
    let near = |d: f32| (((d - far) / range - NEAR_START) / (NEAR_FULL - NEAR_START)).clamp(0.0, 1.0);

    let mut mask = enlarge(depth, model_size(w, h), (w, h));
    for value in &mut mask {
        *value = near(*value);
    }
    snap_to_edges(&picture.luma(), &mut mask, w);
    mask.iter().map(|v| (((v - EDGE_LOW) / (EDGE_HIGH - EDGE_LOW)).clamp(0.0, 1.0) * 255.0).round() as u8).collect()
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
    fn a_picture_without_depth_has_no_foreground() {
        let picture = hill(320, 200, 100);
        let (mw, mh) = model_size(320, 200);
        for flat in [1.0, f32::NAN, f32::INFINITY] {
            assert!(foreground(&picture, &vec![flat; mw * mh]).iter().all(|&v| v == 0));
        }
    }
}
