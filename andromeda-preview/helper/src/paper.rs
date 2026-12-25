//! The paper a page shows on. Pages render on white; for another paper their pixels are mapped once drawn, and the
//! photos on the page keep their colours.

use crate::proto::{PAPER_CREAM, PAPER_DARK};

/// A paper colour and the ink that takes the place of black on it, as (blue, green, red): cairo's byte order.
type Tone = [u8; 3];

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Paper {
    #[default]
    White,
    Cream,
    Dark,
}

/// A part of the drawn pixels: x0, y0, x1, y1, the end not included.
pub type Area = [usize; 4];

const CREAM: (Tone, Tone) = ([0xdd, 0xee, 0xf6], [0x1b, 0x29, 0x33]);
const DARK: (Tone, Tone) = ([0x20, 0x1b, 0x1b], [0xe2, 0xdc, 0xdc]);

/// A channel is paper white from here.
const LIGHT: u8 = 240;
/// A picture with a larger part of it paper white is a drawing or a chart, not a photo.
const MOST_LIGHT: f64 = 0.4;
/// Samples taken along each side of a picture.
const SAMPLES: usize = 32;

impl Paper {
    /// The wire's number; an unknown one is white.
    #[must_use]
    pub const fn from_wire(value: u32) -> Self {
        match value {
            PAPER_CREAM => Self::Cream,
            PAPER_DARK => Self::Dark,
            _ => Self::White,
        }
    }

    /// Maps the pixels of a page drawn on white (cairo ARGB32, opaque) to this paper, all but those in `keep`.
    pub fn apply(self, data: &mut [u8], stride: usize, width: usize, keep: &[Area]) {
        let ((paper, ink), invert) = match self {
            Self::White => return,
            Self::Cream => (CREAM, false),
            Self::Dark => (DARK, true),
        };
        // Black becomes the ink and white the paper; what lies between keeps its place between them.
        let mut table = [[0u8; 256]; 3];
        for (channel, row) in table.iter_mut().enumerate() {
            let (from, to) = if invert { (paper[channel], ink[channel]) } else { (ink[channel], paper[channel]) };
            for (value, out) in row.iter_mut().enumerate() {
                let (from, to, value) = (usize::from(from), usize::from(to), value);
                *out = u8::try_from((from * (255 - value) + to * value + 127) / 255).unwrap_or(u8::MAX);
            }
        }
        for (y, line) in data.chunks_mut(stride).enumerate() {
            let mut x = 0;
            while x < width {
                if let Some(photo) = keep.iter().find(|k| (k[1]..k[3]).contains(&y) && (k[0]..k[2]).contains(&x)) {
                    x = photo[2];
                    continue;
                }
                let end = keep
                    .iter()
                    .filter(|k| (k[1]..k[3]).contains(&y) && k[0] > x)
                    .map(|k| k[0])
                    .fold(width, usize::min);
                for px in line[x * 4..end * 4].as_chunks_mut::<4>().0 {
                    // Inverted lightness, same hue: a red heading stays red.
                    let shift = if invert {
                        let (least, most) = (px[0].min(px[1]).min(px[2]), px[0].max(px[1]).max(px[2]));
                        255 - i32::from(least) - i32::from(most)
                    } else {
                        0
                    };
                    let most = if invert { 255 - luma([px[0], px[1], px[2]]) * 3 / 4 } else { 255 };
                    for value in &mut px[..3] {
                        *value = u8::try_from((i32::from(*value) + shift).clamp(0, 255)).unwrap_or(u8::MAX);
                    }
                    // A bright yellow is as light as its opposite: a highlight gets darker still, for the light words on it.
                    let light = luma([px[0], px[1], px[2]]);
                    for channel in 0..3 {
                        let value = u32::from(px[channel]);
                        let value = if light > most { value * most / light } else { value };
                        px[channel] = table[channel][value as usize];
                    }
                }
                x = end;
            }
        }
    }
}

/// How light a colour looks, 0 to 255.
fn luma([blue, green, red]: Tone) -> u32 {
    (19 * u32::from(blue) + 183 * u32::from(green) + 54 * u32::from(red)) / 256
}

/// Whether the picture drawn in `area` is a photo, by how little of it is paper white.
#[must_use]
pub fn is_photo(data: &[u8], stride: usize, area: Area) -> bool {
    let [x0, y0, x1, y1] = area;
    if x1 <= x0 || y1 <= y0 {
        return false;
    }
    let step = |from: usize, to: usize| (from..to).step_by(((to - from) / SAMPLES).max(1));
    let (mut light, mut all) = (0u32, 0u32);
    for y in step(y0, y1) {
        for x in step(x0, x1) {
            let Some(px) = data.get(y * stride + x * 4..y * stride + x * 4 + 3) else { continue };
            all += 1;
            light += u32::from(px.iter().all(|&c| c >= LIGHT));
        }
    }
    all > 0 && f64::from(light) <= MOST_LIGHT * f64::from(all)
}

#[cfg(test)]
mod tests {
    use super::*;

    const WHITE: [u8; 4] = [255, 255, 255, 255];
    const BLACK: [u8; 4] = [0, 0, 0, 255];
    const RED: [u8; 4] = [0, 0, 255, 255];

    fn mapped(paper: Paper, px: [u8; 4]) -> [u8; 4] {
        let mut data = px;
        paper.apply(&mut data, 4, 1, &[]);
        data
    }

    #[test]
    fn white_paper_changes_nothing() {
        assert_eq!(mapped(Paper::White, RED), RED);
        assert_eq!(Paper::from_wire(7), Paper::White);
    }

    #[test]
    fn paper_and_ink_take_the_place_of_white_and_black() {
        assert_eq!(mapped(Paper::Cream, WHITE)[..3], CREAM.0);
        assert_eq!(mapped(Paper::Cream, BLACK)[..3], CREAM.1);
        assert_eq!(mapped(Paper::Dark, WHITE)[..3], DARK.0);
        assert_eq!(mapped(Paper::Dark, BLACK)[..3], DARK.1);
        assert_eq!(mapped(Paper::Dark, WHITE)[3], 255);
    }

    #[test]
    fn a_colour_keeps_its_hue_on_dark_paper() {
        let red = mapped(Paper::Dark, RED);
        assert!(red[2] > 200 && red[0] < 60 && red[1] < 60, "{red:?}");
        // A light yellow mark becomes a dark one that light text reads on.
        let mark = mapped(Paper::Dark, [140, 235, 255, 255]);
        assert!(mark[2] < 150 && mark[2] >= mark[1] && mark[1] > mark[0], "{mark:?}");
        // So does the strong yellow of a highlighter.
        let strong = mapped(Paper::Dark, [0, 212, 255, 255]);
        assert!(strong[2] < 150 && strong[2] >= strong[1] && strong[1] > strong[0] + 40, "{strong:?}");
    }

    #[test]
    fn photos_keep_their_pixels_and_the_rest_of_the_row_changes() {
        // Two rows of six pixels and a stride with padding.
        let stride = 28;
        let mut data = vec![255u8; stride * 2];
        Paper::Dark.apply(&mut data, stride, 6, &[[1, 0, 3, 1], [4, 0, 9, 2]]);
        let px = |x: usize, y: usize| data[y * stride + x * 4];
        assert_eq!([px(0, 0), px(1, 0), px(2, 0), px(3, 0), px(4, 0), px(5, 0)], [32, 255, 255, 32, 255, 255]);
        assert_eq!([px(0, 1), px(1, 1), px(3, 1), px(4, 1), px(5, 1)], [32, 32, 32, 255, 255]);
        assert_eq!(data[24..28], [255; 4], "the padding stays");
    }

    #[test]
    fn a_chart_on_white_is_no_photo() {
        let stride = 40 * 4;
        let mut data = vec![255u8; stride * 40];
        assert!(!is_photo(&data, stride, [0, 0, 40, 40]));
        for row in data.chunks_mut(stride).take(30) {
            row.fill(90);
        }
        assert!(is_photo(&data, stride, [0, 0, 40, 40]));
        assert!(!is_photo(&data, stride, [5, 5, 5, 9]));
    }
}
