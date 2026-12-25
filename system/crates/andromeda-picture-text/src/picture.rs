//! A picture in the sandboxed child: resized for the models, and lines cut out of it.

use crate::geom::{Quad, dist, lerp};

#[derive(Clone)]
pub struct Picture {
    pub width: usize,
    pub height: usize,
    /// Interleaved blue, green, red: the channel order the models were trained on.
    pub data: Vec<u8>,
}

/// For each target position: the two source positions around it and the share of the second.
fn axis(to: usize, from: usize) -> Vec<(usize, usize, f32)> {
    let scale = from as f32 / to as f32;
    (0..to)
        .map(|i| {
            let p = ((i as f32 + 0.5) * scale - 0.5).max(0.0);
            let low = (p as usize).min(from - 1);
            (low, (low + 1).min(from - 1), (p - low as f32).min(1.0))
        })
        .collect()
}

impl Picture {
    pub fn pixel(&self, x: usize, y: usize) -> &[u8] {
        &self.data[(y * self.width + x) * 3..][..3]
    }

    /// Bilinear with pixel centres at half positions and no antialiasing, as `OpenCV`'s `INTER_LINEAR`.
    #[must_use]
    pub fn resize(&self, width: usize, height: usize) -> Self {
        if (width, height) == (self.width, self.height) {
            return self.clone();
        }
        let (xs, ys) = (axis(width, self.width), axis(height, self.height));
        let row = |y: usize| &self.data[y * self.width * 3..(y + 1) * self.width * 3];
        let mut data = vec![0u8; width * height * 3];
        for (out, &(y0, y1, fy)) in data.chunks_exact_mut(width * 3).zip(&ys) {
            let (top, bottom) = (row(y0), row(y1));
            for (out, &(x0, x1, fx)) in out.as_chunks_mut::<3>().0.iter_mut().zip(&xs) {
                for c in 0..3 {
                    let a = f32::from(top[x0 * 3 + c]) * (1.0 - fx) + f32::from(top[x1 * 3 + c]) * fx;
                    let b = f32::from(bottom[x0 * 3 + c]) * (1.0 - fx) + f32::from(bottom[x1 * 3 + c]) * fx;
                    out[c] = (a * (1.0 - fy) + b * fy + 0.5) as u8;
                }
            }
        }
        Self { width, height, data }
    }

    /// Bicubic; outside the picture its edge goes on.
    fn cubic(&self, x: f32, y: f32) -> [u8; 3] {
        fn weights(t: f32) -> [f32; 4] {
            const A: f32 = -0.75;
            let weight = |d: f32| {
                if d <= 1.0 {
                    ((A + 2.0) * d - (A + 3.0)) * d * d + 1.0
                } else {
                    ((A * d - 5.0 * A) * d + 8.0 * A) * d - 4.0 * A
                }
            };
            [weight(t + 1.0), weight(t), weight(1.0 - t), weight(2.0 - t)]
        }
        let (x0, y0) = (x.floor(), y.floor());
        let (wx, wy) = (weights(x - x0), weights(y - y0));
        let mut sum = [0.0f32; 3];
        for (j, wy) in wy.iter().enumerate() {
            let sy = (y0 as isize + j as isize - 1).clamp(0, self.height as isize - 1) as usize;
            for (i, wx) in wx.iter().enumerate() {
                let sx = (x0 as isize + i as isize - 1).clamp(0, self.width as isize - 1) as usize;
                for (sum, &value) in sum.iter_mut().zip(self.pixel(sx, sy)) {
                    *sum += f32::from(value) * wx * wy;
                }
            }
        }
        sum.map(|v| (v + 0.5).clamp(0.0, 255.0) as u8)
    }

    /// The picture inside `quad`, straightened so that its text runs from the left.
    #[must_use]
    pub fn straighten(&self, quad: &Quad) -> Self {
        let width = dist(quad[0], quad[1]).max(dist(quad[3], quad[2])).max(1.0) as usize;
        let height = dist(quad[0], quad[3]).max(dist(quad[1], quad[2])).max(1.0) as usize;
        let mut data = Vec::with_capacity(width * height * 3);
        for v in 0..height {
            let down = v as f32 / height as f32;
            let (left, right) = (lerp(quad[0], quad[3], down), lerp(quad[1], quad[2], down));
            for u in 0..width {
                let p = lerp(left, right, u as f32 / width as f32);
                data.extend_from_slice(&self.cubic(p[0], p[1]));
            }
        }
        Self { width, height, data }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 4 x 2, each pixel's blue channel its own number.
    fn numbered() -> Picture {
        Picture { width: 4, height: 2, data: (0..8u8).flat_map(|n| [n * 10, 0, 0]).collect() }
    }

    fn blues(picture: &Picture) -> Vec<u8> {
        picture.data.as_chunks::<3>().0.iter().map(|p| p[0]).collect()
    }

    #[test]
    fn a_quad_that_starts_at_another_corner_turns_the_cut() {
        let picture = numbered();
        let upright = [[0.0, 0.0], [4.0, 0.0], [4.0, 2.0], [0.0, 2.0]];
        assert_eq!(blues(&picture.straighten(&upright)), [0, 10, 20, 30, 40, 50, 60, 70]);
        // From the top right corner the text runs down the picture.
        let downwards = picture.straighten(&crate::geom::turned(&upright, 1));
        assert_eq!((downwards.width, downwards.height), (2, 4));
        assert_eq!(picture.resize(2, 1).width, 2);
    }
}
