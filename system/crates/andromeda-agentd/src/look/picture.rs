use anyhow::{Result, ensure};
use base64::prelude::*;
use png::{BitDepth, ColorType, Compression, Encoder, Filter};

use super::frame::Frame;
use super::{Part, Picture, Rect};

fn coverage(rects: &[Rect], content: Rect) -> i64 {
    let mut edges: Vec<_> = rects.iter().flat_map(|r| [r.x.max(0), r.right().min(content.right())]).collect();
    edges.sort_unstable();
    edges.dedup();
    let mut total = 0;
    for pair in edges.windows(2) {
        if pair[0] < 0 || pair[1] > content.right() {
            continue;
        }
        let mut spans: Vec<_> = rects
            .iter()
            .filter(|r| r.x <= pair[0] && r.right() >= pair[1])
            .map(|r| (r.y.max(0), r.bottom().min(content.bottom())))
            .collect();
        spans.sort_unstable();
        let mut end = 0;
        for (top, bottom) in spans {
            total += (pair[1] - pair[0]) * (bottom - end.max(top)).max(0);
            end = end.max(bottom);
        }
    }
    total
}

#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn size(rect: Rect, scale: f64) -> (u32, u32) {
    let side = |n| ((f64::from(n) * scale).floor() as u32).max(1);
    (side(rect.width), side(rect.height))
}

fn fit(rects: &[Rect], scale: f64, budget: u32) -> Result<f64> {
    ensure!(rects.len() <= budget as usize, "more pictures than pixels");
    let pixels = |s| {
        rects
            .iter()
            .map(|&r| {
                let (w, h) = size(r, s);
                u64::from(w) * u64::from(h)
            })
            .sum::<u64>()
    };
    if pixels(scale) <= u64::from(budget) {
        return Ok(scale);
    }
    let area: f64 = rects.iter().map(|r| f64::from(r.width) * f64::from(r.height)).sum();
    let mut high = (f64::from(budget) / area).sqrt();
    if pixels(high) <= u64::from(budget) {
        return Ok(high);
    }
    // A narrow crop still needs one pixel across.
    let mut low = 0.0;
    for _ in 0..32 {
        let mid = f64::midpoint(low, high);
        if pixels(mid) <= u64::from(budget) {
            low = mid;
        } else {
            high = mid;
        }
    }
    Ok(low)
}

impl Frame {
    #[allow(clippy::cast_possible_truncation)]
    fn padded(&self, rect: Rect) -> Result<Rect> {
        let x = (rect.x - 8).max(self.x);
        let y = (rect.y - 8).max(self.y);
        let end = |origin: i64, n: u32| origin.saturating_add((f64::from(n) / self.scale).floor() as i64);
        let right = (rect.right() + 8).min(end(self.x, self.width).max(rect.right()));
        let bottom = (rect.bottom() + 8).min(end(self.y, self.height).max(rect.bottom()));
        Ok(Rect { x, y, width: (right - x).try_into()?, height: (bottom - y).try_into()? })
    }

    pub fn draw(&self, parts: &mut Vec<Part>, mode: Picture, budget: u32) -> Result<u32> {
        let draw = |p: &Part| match mode {
            Picture::Auto => p.text.is_empty() || p.needs_picture,
            Picture::Always => true,
            Picture::Never => false,
        };
        let content = self.changes.content();
        let inside = |r: Rect| r.x >= 0 && r.y >= 0 && r.right() <= content.right() && r.bottom() <= content.bottom();
        let interior: Vec<_> =
            parts.iter().filter(|p| draw(p) && inside(p.rect)).map(|p| self.padded(p.rect)).collect::<Result<_>>()?;
        let collapse = coverage(&interior, content) * 5 > content.right() * content.bottom() * 3;
        if collapse {
            let mut whole = Part::new(content, false);
            whole.needs_picture = true;
            parts.retain_mut(|part| {
                if !inside(part.rect) {
                    part.needs_picture = true;
                    return true;
                }
                whole.text.append(&mut part.text);
                false
            });
            parts.insert(0, whole);
        }
        let rects: Vec<_> = parts
            .iter()
            .filter(|p| draw(p))
            .map(|p| if collapse && !p.popup { Ok(content) } else { self.padded(p.rect) })
            .collect::<Result<_>>()?;
        if rects.is_empty() {
            return Ok(0);
        }
        let scale = fit(&rects, self.scale.min(1.0), budget)?;
        let mut pixels = 0;
        for (part, rect) in parts.iter_mut().filter(|p| draw(p)).zip(rects) {
            part.rect = rect;
            let (width, height) = size(rect, scale);
            part.png = Some(BASE64_STANDARD.encode(self.png(rect, width, height)?));
            part.scale = Some(scale);
            pixels += width * height;
        }
        Ok(pixels)
    }

    pub fn preview(&self, budget: u32) -> Result<Vec<u8>> {
        let rect = self.changes.popups.iter().try_fold(self.changes.content(), |r, p| r.union(p.rect))?;
        let scale = fit(&[rect], self.scale.min(1.0), budget)?;
        let (width, height) = size(rect, scale);
        self.png(rect, width, height)
    }

    fn png(&self, rect: Rect, width: u32, height: u32) -> Result<Vec<u8>> {
        let rgb = self.rgb(rect, width, height);
        let mut png = Vec::new();
        let mut encoder = Encoder::new(&mut png, width, height);
        encoder.set_color(ColorType::Rgb);
        encoder.set_depth(BitDepth::Eight);
        encoder.set_compression(Compression::Fast);
        encoder.set_filter(Filter::Paeth);
        let mut writer = encoder.write_header()?;
        writer.write_image_data(&rgb)?;
        writer.finish()?;
        Ok(png)
    }

    fn rgb(&self, rect: Rect, width: u32, height: u32) -> Vec<u8> {
        let (x, y, sw, sh) = self.crop(rect);
        let mut out = Vec::with_capacity((width * height * 3) as usize);
        // Compositing premultiplied BGRA over black leaves the colour channels unchanged.
        if (sw, sh) == (width, height) {
            for row in y..y + sh {
                let start = ((row * self.width + x) * 4) as usize;
                for pixel in self.data[start..start + (sw * 4) as usize].as_chunks::<4>().0 {
                    out.extend_from_slice(&[pixel[2], pixel[1], pixel[0]]);
                }
            }
            return out;
        }
        let area = u64::from(sw) * u64::from(sh);
        for j in 0..height {
            for i in 0..width {
                let mut sums = [0_u64; 3];
                for (row, wy) in overlaps(j, sh, height) {
                    for (col, wx) in overlaps(i, sw, width) {
                        let at = (((row + y) * self.width + col + x) * 4) as usize;
                        let weight = u64::from(wy) * u64::from(wx);
                        for (sum, byte) in sums.iter_mut().zip(&self.data[at..]) {
                            *sum += weight * u64::from(*byte);
                        }
                    }
                }
                out.extend(sums.into_iter().rev().map(|sum| average(sum, area)));
            }
        }
        out
    }
}

#[allow(clippy::cast_possible_truncation)]
fn average(sum: u64, area: u64) -> u8 {
    ((sum + area / 2) / area) as u8
}

fn overlaps(index: u32, source: u32, target: u32) -> impl Iterator<Item = (u32, u32)> {
    let start = index * source;
    let end = start + source;
    (start / target..end.div_ceil(target)).map(move |i| (i, end.min((i + 1) * target) - start.max(i * target)))
}
