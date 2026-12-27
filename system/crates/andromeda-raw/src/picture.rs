//! Pictures as rows of colours, and the ways to make them smaller.

/// Red, green, blue in rows.
pub struct Picture {
    pub width: usize,
    pub height: usize,
    pub rgb: Vec<[f32; 3]>,
}

impl Picture {
    pub fn at(&self, x: usize, y: usize) -> [f32; 3] {
        self.rgb[y * self.width + x]
    }

    /// Between the pixels; past the edge the edge goes on. 0, 0 is the middle of the first pixel.
    pub fn between(&self, x: f32, y: f32) -> [f32; 3] {
        let x = x.clamp(0.0, (self.width - 1) as f32);
        let y = y.clamp(0.0, (self.height - 1) as f32);
        let (x0, y0) = (x as usize, y as usize);
        let (x1, y1) = ((x0 + 1).min(self.width - 1), (y0 + 1).min(self.height - 1));
        let (fx, fy) = (x - x0 as f32, y - y0 as f32);
        let (a, b, c, d) = (self.at(x0, y0), self.at(x1, y0), self.at(x0, y1), self.at(x1, y1));
        std::array::from_fn(|i| (a[i] * (1.0 - fx) + b[i] * fx) * (1.0 - fy) + (c[i] * (1.0 - fx) + d[i] * fx) * fy)
    }

    /// Each pixel the average of the ones it covers.
    pub fn shrunk(
        width: usize,
        height: usize,
        to: (usize, usize),
        pixel: impl Fn(usize, usize) -> [f32; 3] + Sync,
    ) -> Self {
        let (w, h) = (to.0.clamp(1, width), to.1.clamp(1, height));
        let mut rgb = vec![[0.0; 3]; w * h];
        by_rows(&mut rgb, w, |y, row| {
            let (top, bottom) = (y * height / h, (y + 1) * height / h);
            for (x, out) in row.iter_mut().enumerate() {
                let (left, right) = (x * width / w, (x + 1) * width / w);
                let mut sum = [0.0; 3];
                for v in top..bottom {
                    for u in left..right {
                        let p = pixel(u, v);
                        (0..3).for_each(|i| sum[i] += p[i]);
                    }
                }
                *out = sum.map(|s| s / ((bottom - top) * (right - left)) as f32);
            }
        });
        Self { width: w, height: h, rgb }
    }

    /// At most `longest` pixels on its longer side.
    #[must_use]
    pub fn within(&self, longest: usize) -> Self {
        let to = fitted(self.width, self.height, longest);
        Self::shrunk(self.width, self.height, to, |x, y| self.at(x, y))
    }
}

pub fn fitted(width: usize, height: usize, longest: usize) -> (usize, usize) {
    let side = width.max(height).max(1);
    if side <= longest { (width, height) } else { ((width * longest / side).max(1), (height * longest / side).max(1)) }
}

/// The rows of `out` shared among a few threads: `work` gets a row's number and its pixels.
pub fn by_rows<T: Send>(out: &mut [T], width: usize, work: impl Fn(usize, &mut [T]) + Sync) {
    let rows = out.len().checked_div(width).unwrap_or(0);
    let threads = std::thread::available_parallelism().map_or(1, std::num::NonZero::get).min(8);
    let share = rows.div_ceil(threads).max(1);
    std::thread::scope(|scope| {
        for (i, part) in out.chunks_mut(share * width).enumerate() {
            let work = &work;
            scope.spawn(move || {
                for (y, row) in part.chunks_mut(width).enumerate() {
                    work(i * share + y, row);
                }
            });
        }
    });
}
