//! Finds the thing at a point of a photo: the photo as the model reads it, and the answer picked from what the model says.

#![allow(clippy::cast_precision_loss, clippy::cast_possible_truncation, clippy::cast_sign_loss)]

use anyhow::{Context, Result, ensure};
use std::io::{ErrorKind, Read};

const MAGIC: &[u8; 4] = b"APP1";
const MAX_SIDE: usize = 1024;
/// Side of the model's square input, of the photo in it at most, and of the grid it answers with.
pub const INPUT: usize = 1024;
pub const GRID: usize = 256;
/// Answers to one press: one for several presses together, then a small, a middle and a large thing.
pub const ANSWERS: usize = 4;
const MEAN: [f32; 3] = [123.675, 116.28, 103.53];
const DEVIATION: [f32; 3] = [58.395, 57.12, 57.375];
/// A score of the grid in the byte sent for it: eighths, so 0 is the edge and 16 is far inside.
const EIGHTHS: f32 = 8.0;

pub struct Photo {
    pub width: usize,
    pub height: usize,
    rgb: Vec<u8>,
}

impl Photo {
    /// `APP1`, width and height as little-endian u32, then RGB bytes; the longer side at most 1024.
    pub fn read(input: &mut impl Read) -> Result<Self> {
        let mut magic = [0; 4];
        let mut sides = [[0; 4]; 2];
        input.read_exact(&mut magic).context("read header")?;
        ensure!(&magic == MAGIC, "not a photo");
        for side in &mut sides {
            input.read_exact(side).context("read header")?;
        }
        let [width, height] = sides.map(|side| u32::from_le_bytes(side) as usize);
        for side in [width, height] {
            ensure!((1..=MAX_SIDE).contains(&side), "unsupported size {width}x{height}");
        }
        let mut rgb = vec![0; width * height * 3];
        input.read_exact(&mut rgb).context("read pixels")?;
        Ok(Self { width, height, rgb })
    }

    fn scale(&self) -> f32 {
        INPUT as f32 / self.width.max(self.height) as f32
    }

    /// Planes R, G, B of `INPUT` x `INPUT`: the photo from the top left with its longer side the whole input, zeros after it.
    pub fn planes(&self) -> Vec<f32> {
        let scale = self.scale();
        let part = |side: usize| ((side as f32 * scale).round() as usize).clamp(1, INPUT);
        let (w, h) = (part(self.width), part(self.height));
        let mut planes = vec![0.0; 3 * INPUT * INPUT];
        let position = |i: usize, side: usize| {
            let at = ((i as f32 + 0.5) / scale - 0.5).clamp(0.0, (side - 1) as f32);
            let first = at as usize;
            (first, (first + 1).min(side - 1), at - first as f32)
        };
        for y in 0..h {
            let (top, bottom, down) = position(y, self.height);
            for x in 0..w {
                let (left, right, across) = position(x, self.width);
                for channel in 0..3 {
                    let at = |row: usize, column: usize| f32::from(self.rgb[(row * self.width + column) * 3 + channel]);
                    let mix = |row: usize| at(row, left) + (at(row, right) - at(row, left)) * across;
                    let value = mix(top) + (mix(bottom) - mix(top)) * down;
                    planes[(channel * INPUT + y) * INPUT + x] = (value - MEAN[channel]) / DEVIATION[channel];
                }
            }
        }
        planes
    }

    /// A point of the photo, 0 to 1 each way, in the input.
    pub fn point(&self, u: f32, v: f32) -> [f32; 2] {
        let scale = self.scale();
        [u.clamp(0.0, 1.0) * self.width as f32 * scale, v.clamp(0.0, 1.0) * self.height as f32 * scale]
    }

    /// The cells of the grid that the photo fills.
    fn cells(&self) -> (usize, usize) {
        let long = self.width.max(self.height);
        ((self.width * GRID).div_ceil(long), (self.height * GRID).div_ceil(long))
    }
}

/// The next press, two little-endian f32; none at the end of the input.
pub fn next_press(input: &mut impl Read) -> Result<Option<(f32, f32)>> {
    let mut bytes = [0; 8];
    match input.read_exact(&mut bytes) {
        Err(error) if error.kind() == ErrorKind::UnexpectedEof => return Ok(None),
        done => done.context("read press")?,
    }
    let [u, v] =
        [[bytes[0], bytes[1], bytes[2], bytes[3]], [bytes[4], bytes[5], bytes[6], bytes[7]]].map(f32::from_le_bytes);
    ensure!(u.is_finite() && v.is_finite(), "a press nowhere");
    Ok(Some((u, v)))
}

/// Which of the model's answers a person means, from how sure the model is of each: the whole of a thing rather than a
/// piece of it, unless the model is clearly surer of the piece.
pub fn meant(masks: &[f32], sure: &[f32], photo: &Photo) -> Option<usize> {
    const WHOLE: f32 = 0.06; // how much less sure of the larger one it may be
    const LEAST: f32 = 0.5;
    let (across, down) = photo.cells();
    let area = |answer: usize| {
        let mask = &masks[answer * GRID * GRID..][..GRID * GRID];
        mask.as_chunks::<GRID>()
            .0
            .iter()
            .take(down)
            .map(|row| row[..across].iter().filter(|&&v| v > 0.0).count())
            .sum::<usize>()
    };
    let best = (1..ANSWERS).map(|i| sure[i]).fold(f32::NEG_INFINITY, f32::max);
    if best.is_nan() || best < LEAST {
        return None;
    }
    // Everything there is, is not a thing.
    (1..ANSWERS)
        .filter(|&i| sure[i] >= best - WHOLE)
        .map(|i| (area(i), i))
        .filter(|&(cells, _)| cells > 0 && cells * 20 < across * down * 19)
        .max()
        .map(|(_, i)| i)
}

/// How little an answer changes when its edge is drawn a little further in or out, 0 to 1. A press close to something else
/// often gets an answer that wavers.
pub fn steadiness(masks: &[f32], answer: usize, photo: &Photo) -> f32 {
    let (across, down) = photo.cells();
    let mask = &masks[answer * GRID * GRID..][..GRID * GRID];
    let over = |least: f32| {
        mask.chunks(GRID).take(down).map(|row| row[..across].iter().filter(|&&v| v > least).count()).sum::<usize>()
    };
    over(1.0) as f32 / over(-1.0).max(1) as f32
}

/// From this steadiness on an answer stands; below it the model is asked again, with a second point.
pub const STEADY: f32 = 0.9;

/// The point of the photo, 0 to 1 each way, that an answer is surest of together with what lies around it.
pub fn surest(masks: &[f32], answer: usize, photo: &Photo) -> (f32, f32) {
    const AROUND: usize = 2;
    let (across, down) = photo.cells();
    let mask = &masks[answer * GRID * GRID..][..GRID * GRID];
    let sum = |x: usize, y: usize| {
        let (left, right) = (x.saturating_sub(AROUND), (x + AROUND).min(across - 1));
        let (top, bottom) = (y.saturating_sub(AROUND), (y + AROUND).min(down - 1));
        let cells = ((right - left + 1) * (bottom - top + 1)) as f32;
        (top..=bottom).map(|row| mask[row * GRID + left..=row * GRID + right].iter().sum::<f32>()).sum::<f32>() / cells
    };
    let (mut best, mut at) = (f32::NEG_INFINITY, (0, 0));
    for y in 0..down {
        for x in 0..across {
            let here = sum(x, y);
            if here > best {
                (best, at) = (here, (x, y));
            }
        }
    }
    ((at.0 as f32 + 0.5) / across as f32, (at.1 as f32 + 0.5) / down as f32)
}

/// The scores of one answer as bytes, above 0 = in the thing.
pub fn scores(masks: &[f32], answer: usize) -> Vec<u8> {
    masks[answer * GRID * GRID..][..GRID * GRID]
        .iter()
        .map(|&v| (v * EIGHTHS).round().clamp(-127.0, 127.0) as i8)
        .map(i8::cast_unsigned)
        .collect()
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    fn stream(width: u32, height: u32, rgb: &[u8]) -> Vec<u8> {
        [MAGIC, &width.to_le_bytes()[..], &height.to_le_bytes()[..], rgb].concat()
    }

    fn photo(width: usize, height: usize) -> Photo {
        Photo::read(&mut stream(width as u32, height as u32, &vec![200; width * height * 3]).as_slice()).unwrap()
    }

    #[test]
    fn a_header_that_lies_is_refused() {
        for bad in [
            stream(0, 10, &[]),
            stream(u32::MAX, u32::MAX, &[]),
            stream(1025, 10, &[]),
            stream(8, 8, &[0; 191]),
            b"JPEG".to_vec(),
            vec![],
        ] {
            assert!(Photo::read(&mut bad.as_slice()).is_err());
        }
    }

    #[test]
    fn a_photo_fills_the_input_along_its_longer_side() {
        for (w, h) in [(1024, 683), (300, 200), (1, 1024), (64, 64)] {
            let photo = photo(w, h);
            let planes = photo.planes();
            assert_eq!(planes.len(), 3 * INPUT * INPUT);
            let [right, bottom] = photo.point(1.0, 1.0);
            assert!((right.max(bottom) - INPUT as f32).abs() < 0.5);
            let inside = (bottom as usize - 1) * INPUT + right as usize - 1;
            assert!((planes[inside] - (200.0 - MEAN[0]) / DEVIATION[0]).abs() < 1e-3);
            if h < w {
                assert!(planes[(INPUT - 1) * INPUT].abs() < f32::EPSILON);
            }
        }
    }

    #[test]
    fn presses_end_with_the_input() {
        let bytes = [0.25_f32.to_le_bytes(), 0.75_f32.to_le_bytes()].concat();
        let mut input = bytes.as_slice();
        assert_eq!(next_press(&mut input).unwrap(), Some((0.25, 0.75)));
        assert_eq!(next_press(&mut input).unwrap(), None);
        assert!(next_press(&mut [f32::NAN.to_le_bytes(), f32::NAN.to_le_bytes()].concat().as_slice()).is_err());
    }

    #[test]
    fn an_answer_that_wavers_is_told_from_a_steady_one() {
        let photo = photo(1024, 512);
        let mut masks = vec![-4.0; ANSWERS * GRID * GRID];
        for (row, cells) in masks[GRID * GRID..][..GRID * GRID].chunks_mut(GRID).enumerate() {
            cells.fill(if row < 20 {
                4.0
            } else if row < 40 {
                0.5
            } else {
                -4.0
            });
        }
        masks[2 * GRID * GRID..][..20 * GRID].fill(4.0);
        // What lies below the photo in the square is no part of it.
        masks[2 * GRID * GRID + 200 * GRID..][..GRID].fill(0.0);
        assert!((steadiness(&masks, 1, &photo) - 0.5).abs() < 1e-6);
        assert!((steadiness(&masks, 2, &photo) - 1.0).abs() < 1e-6);
        assert!(steadiness(&masks, 3, &photo).abs() < f32::EPSILON);
        masks[2 * GRID * GRID + 10 * GRID + 100..][..3].fill(20.0);
        let (u, v) = surest(&masks, 2, &photo);
        assert!((u - 101.5 / 256.0).abs() < 0.01 && (v - 10.5 / 128.0).abs() < 0.03, "{u} {v}");
    }

    #[test]
    fn the_whole_thing_wins_over_a_piece_of_it() {
        let photo = photo(1024, 512);
        let mut masks = vec![-4.0; ANSWERS * GRID * GRID];
        let mut fill = |answer: usize, rows: usize| masks[answer * GRID * GRID..][..rows * GRID].fill(4.0);
        fill(1, 10);
        fill(2, 40);
        fill(3, 256);
        // The third is the whole photo, which nobody means.
        assert_eq!(meant(&masks, &[0.99, 0.95, 0.92, 0.94], &photo), Some(2));
        assert_eq!(meant(&masks, &[0.99, 0.95, 0.7, 0.94], &photo), Some(1));
        assert_eq!(meant(&masks, &[0.99, 0.2, 0.3, 0.1], &photo), None);
        assert_eq!(meant(&masks, &[f32::NAN; 4], &photo), None);
        let bytes = scores(&masks, 2);
        assert_eq!((bytes[0].cast_signed(), bytes[GRID * 41].cast_signed()), (32, -32));
    }
}
