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
/// From this steadiness on an answer stands, 0 to 1.
const STEADY: f32 = 0.7;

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

    /// Planes R, G, B of `INPUT` x `INPUT`: the photo stretched over the whole of it, as the model learned.
    pub fn planes(&self) -> Vec<f32> {
        let mut planes = vec![0.0; 3 * INPUT * INPUT];
        let position = |i: usize, side: usize| {
            let at = ((i as f32 + 0.5) * side as f32 / INPUT as f32 - 0.5).clamp(0.0, (side - 1) as f32);
            let first = at as usize;
            (first, (first + 1).min(side - 1), at - first as f32)
        };
        for y in 0..INPUT {
            let (top, bottom, down) = position(y, self.height);
            for x in 0..INPUT {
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
}

/// A point of the photo, 0 to 1 each way, in the input.
pub fn point(u: f32, v: f32) -> [f32; 2] {
    [u, v].map(|along| along.clamp(0.0, 1.0) * INPUT as f32)
}

/// Whether so many kilobytes are free, going by /proc/meminfo; yes when it does not say.
pub fn enough_free(meminfo: &str, needed: u64) -> bool {
    meminfo
        .lines()
        .find_map(|line| line.strip_prefix("MemAvailable:")?.trim().strip_suffix("kB")?.trim().parse::<u64>().ok())
        .is_none_or(|free| free >= needed)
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

/// The model's answers to one question.
pub struct Said {
    masks: Vec<f32>,
    sure: Vec<f32>,
    /// Per answer: how much of the photo it covers, and how little that changes when its edge is drawn a little further
    /// in or out. Both 0 to 1.
    share: [f32; ANSWERS],
    steady: [f32; ANSWERS],
}

impl Said {
    pub fn new(mut masks: Vec<f32>, sure: Vec<f32>) -> Result<Self> {
        ensure!(masks.len() == ANSWERS * GRID * GRID && sure.len() == ANSWERS, "the model answered in another shape");
        // The model lets go of a thing in its first and last row, also where it goes on past the photo.
        for mask in masks.chunks_mut(GRID * GRID) {
            for (row, inner) in [(0, 2), (1, 2), (GRID - 1, GRID - 3), (GRID - 2, GRID - 3)] {
                mask.copy_within(inner * GRID..(inner + 1) * GRID, row * GRID);
            }
        }
        let over = |answer: usize, least: f32| {
            masks[answer * GRID * GRID..][..GRID * GRID].iter().filter(|&&v| v > least).count() as f32
        };
        let share = std::array::from_fn(|i| over(i, 0.0) / (GRID * GRID) as f32);
        let steady = std::array::from_fn(|i| over(i, 1.0) / over(i, -1.0).max(1.0));
        Ok(Self { masks, sure, share, steady })
    }

    fn mask(&self, answer: usize) -> &[f32] {
        &self.masks[answer * GRID * GRID..][..GRID * GRID]
    }

    /// Nothing at all and all there is are no things.
    fn is_thing(&self, answer: usize) -> bool {
        self.share[answer] > 0.0 && self.share[answer] < 0.95
    }

    /// The answer a person means: the largest that holds. The model is seldom sure of a whole thing (a door, a bunch of
    /// flowers) but draws it steadily, and is sure of any piece; so steadiness counts for more than sureness.
    pub fn meant(&self) -> Option<usize> {
        const LESS_STEADY: f32 = 0.25; // than the steadiest, at most
        let holds = |i: usize| {
            let (sure, steady) = (self.sure[i], self.steady[i]);
            self.is_thing(i) && ((sure >= 0.1 && steady >= STEADY) || (sure >= 0.18 && steady >= 0.35))
        };
        let steadiest = (1..ANSWERS).filter(|&i| holds(i)).map(|i| self.steady[i]).fold(0.0, f32::max);
        (1..ANSWERS)
            .filter(|&i| holds(i) && self.steady[i] >= steadiest - LESS_STEADY)
            .max_by(|&a, &b| self.share[a].total_cmp(&self.share[b]))
    }

    /// Whether an answer wavers, so that the model is better asked again with a second point (`surest`).
    pub fn wavers(&self, answer: usize) -> bool {
        self.steady[answer] < STEADY
    }

    /// The point of the photo, 0 to 1 each way, that an answer is surest of together with what lies around it.
    pub fn surest(&self, answer: usize) -> (f32, f32) {
        const AROUND: usize = 2;
        let mask = self.mask(answer);
        let sum = |x: usize, y: usize| {
            let (left, right) = (x.saturating_sub(AROUND), (x + AROUND).min(GRID - 1));
            let (top, bottom) = (y.saturating_sub(AROUND), (y + AROUND).min(GRID - 1));
            let cells = ((right - left + 1) * (bottom - top + 1)) as f32;
            (top..=bottom).map(|row| mask[row * GRID + left..=row * GRID + right].iter().sum::<f32>()).sum::<f32>()
                / cells
        };
        let (mut best, mut at) = (f32::NEG_INFINITY, (0, 0));
        for y in 0..GRID {
            for x in 0..GRID {
                let here = sum(x, y);
                if here > best {
                    (best, at) = (here, (x, y));
                }
            }
        }
        ((at.0 as f32 + 0.5) / GRID as f32, (at.1 as f32 + 0.5) / GRID as f32)
    }

    /// Which answer to the second question does better than `answer` of `first`: steadier, surer and no smaller.
    pub fn better(&self, first: &Self, answer: usize) -> Option<usize> {
        (0..ANSWERS)
            .filter(|&i| {
                self.is_thing(i)
                    && self.steady[i] > first.steady[answer]
                    && self.sure[i] > first.sure[answer]
                    && self.share[i] >= 0.8 * first.share[answer]
            })
            .max_by(|&a, &b| (self.steady[a] + self.sure[a]).total_cmp(&(self.steady[b] + self.sure[b])))
    }

    /// The scores of one answer as bytes, above 0 = in the thing.
    pub fn scores(&self, answer: usize) -> Vec<u8> {
        self.mask(answer)
            .iter()
            .map(|&v| (v * EIGHTHS).round().clamp(-127.0, 127.0) as i8)
            .map(i8::cast_unsigned)
            .collect()
    }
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
    fn a_photo_fills_the_input() {
        for (w, h) in [(1024, 683), (300, 200), (1, 1024), (64, 64)] {
            let planes = photo(w, h).planes();
            assert_eq!(planes.len(), 3 * INPUT * INPUT);
            assert!(planes[..INPUT * INPUT].iter().all(|v| (v - (200.0 - MEAN[0]) / DEVIATION[0]).abs() < 1e-3));
        }
        let halves = [[0; 3], [255; 3]].concat();
        let planes = Photo::read(&mut stream(2, 1, &halves).as_slice()).unwrap().planes();
        assert!(planes[10] < -2.0 && planes[INPUT - 10] > 2.0, "left stays left");
        assert!((point(0.25, 2.0)[0] - 256.0).abs() < 1e-3 && (point(0.25, 2.0)[1] - 1024.0).abs() < 1e-3);
    }

    #[test]
    fn little_free_memory_is_seen() {
        let said = "MemTotal:       3907740 kB\nMemFree:          90000 kB\nMemAvailable:     512000 kB\n";
        assert!(enough_free(said, 512_000) && !enough_free(said, 512_001));
        assert!(enough_free("", 1) && enough_free("MemAvailable: much", 1));
    }

    #[test]
    fn presses_end_with_the_input() {
        let bytes = [0.25_f32.to_le_bytes(), 0.75_f32.to_le_bytes()].concat();
        let mut input = bytes.as_slice();
        assert_eq!(next_press(&mut input).unwrap(), Some((0.25, 0.75)));
        assert_eq!(next_press(&mut input).unwrap(), None);
        assert!(next_press(&mut [f32::NAN.to_le_bytes(), f32::NAN.to_le_bytes()].concat().as_slice()).is_err());
    }

    /// Answers that are the first rows of the photo: how many it takes for certain, how many more it wavers over, and how
    /// sure it is.
    fn said(answers: [(usize, usize, f32); ANSWERS]) -> Said {
        let mut masks = vec![-4.0; ANSWERS * GRID * GRID];
        for (mask, (certain, wavering, _)) in masks.chunks_mut(GRID * GRID).zip(answers) {
            mask[..certain * GRID].fill(4.0);
            mask[certain * GRID..(certain + wavering) * GRID].fill(0.5);
        }
        Said::new(masks, answers.map(|(_, _, sure)| sure).to_vec()).unwrap()
    }

    #[test]
    fn the_largest_answer_that_holds_is_meant() {
        // Steady and hardly sure, over a piece it is sure of: a door and one of its boards.
        assert_eq!(said([(5, 0, 0.9), (100, 10, 0.2), (10, 0, 0.9), (20, 0, 0.6)]).meant(), Some(1));
        // Nothing the model believes in.
        assert_eq!(said([(5, 0, 0.9), (100, 0, 0.05), (10, 0, 0.9), (20, 0, 0.6)]).meant(), Some(3));
        assert_eq!(said([(5, 0, 0.9), (100, 0, 0.05), (0, 0, 0.9), (20, 0, 0.0)]).meant(), None);
        // The whole photo is nothing anyone means.
        assert_eq!(said([(5, 0, 0.9), (256, 0, 0.99), (10, 0, 0.9), (0, 0, 0.6)]).meant(), Some(2));
        // One that wavers counts only beside others that do.
        assert_eq!(said([(5, 0, 0.9), (50, 50, 0.4), (10, 10, 0.6), (0, 0, 0.6)]).meant(), Some(1));
        assert_eq!(said([(5, 0, 0.9), (50, 50, 0.4), (10, 0, 0.6), (0, 0, 0.6)]).meant(), Some(2));
        assert_eq!(said([(5, 0, f32::NAN); 4]).meant(), None);
        assert!(Said::new(vec![0.0; 5], vec![0.0; 4]).is_err());
    }

    #[test]
    fn a_thing_goes_on_to_the_rim_of_the_photo() {
        let mut masks = vec![4.0; ANSWERS * GRID * GRID];
        for mask in masks.chunks_mut(GRID * GRID) {
            mask[..2 * GRID].fill(-4.0);
            mask[100 * GRID..].fill(-4.0);
        }
        let sky = Said::new(masks, vec![0.9; ANSWERS]).unwrap();
        assert_eq!((sky.scores(1)[5].cast_signed(), sky.scores(1)[255 * GRID].cast_signed()), (32, -32));
    }

    #[test]
    fn a_second_answer_must_be_better_and_no_smaller() {
        let first = said([(0, 0, 0.0), (50, 50, 0.4), (0, 0, 0.0), (0, 0, 0.0)]);
        assert!(first.wavers(1));
        let again = said([(98, 2, 0.8), (10, 0, 0.9), (98, 4, 0.7), (256, 0, 0.99)]);
        assert_eq!(again.better(&first, 1), Some(0));
        assert!(!again.wavers(0));
        assert_eq!(first.better(&again, 0), None);
    }

    #[test]
    fn the_surest_point_lies_amid_the_answer() {
        let mut one = said([(0, 0, 0.0), (0, 0, 0.0), (20, 0, 0.9), (0, 0, 0.0)]);
        one.masks[2 * GRID * GRID + 10 * GRID + 100..][..3].fill(20.0);
        let (u, v) = one.surest(2);
        assert!((u - 101.5 / 256.0).abs() < 0.01 && (v - 10.5 / 256.0).abs() < 0.02, "{u} {v}");
        let bytes = one.scores(2);
        assert_eq!((bytes[0].cast_signed(), bytes[GRID * 41].cast_signed()), (32, -32));
        assert_eq!(bytes[10 * GRID + 101].cast_signed(), 127);
    }
}
