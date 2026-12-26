//! A page shown turned by quarters, clockwise. Only its pixels turn: texts, links and marks keep the places they have
//! in the file.

/// A page index leaves these bits of a request's word to the turn.
const SHIFT: u32 = 30;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Turn(u32);

impl Turn {
    /// The page index and the turn in a request's word.
    #[must_use]
    pub const fn split(word: u32) -> (u32, Self) {
        (word & ((1 << SHIFT) - 1), Self(word >> SHIFT))
    }

    /// The size of a turned page.
    #[must_use]
    pub const fn size(self, (width, height): (f64, f64)) -> (f64, f64) {
        if self.0 % 2 == 1 { (height, width) } else { (width, height) }
    }

    /// Where a point of a page of this size goes, as a cairo matrix.
    #[must_use]
    pub fn matrix(self, (width, height): (f64, f64)) -> cairo::Matrix {
        match self.0 {
            1 => cairo::Matrix::new(0.0, 1.0, -1.0, 0.0, height, 0.0),
            2 => cairo::Matrix::new(-1.0, 0.0, 0.0, -1.0, width, height),
            3 => cairo::Matrix::new(0.0, -1.0, 1.0, 0.0, 0.0, width),
            _ => cairo::Matrix::identity(),
        }
    }

    /// The same for an area: x0, y0, x1, y1.
    #[must_use]
    pub fn area(self, [x0, y0, x1, y1]: [f64; 4], size: (f64, f64)) -> [f64; 4] {
        let matrix = self.matrix(size);
        let (ax, ay) = matrix.transform_point(x0, y0);
        let (bx, by) = matrix.transform_point(x1, y1);
        [ax.min(bx), ay.min(by), ax.max(bx), ay.max(by)]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const PAGE: (f64, f64) = (600.0, 800.0);

    #[test]
    fn a_request_without_a_turn_is_a_page_index() {
        assert_eq!(Turn::split(7), (7, Turn(0)));
        assert_eq!(Turn::split(7 | 3 << SHIFT), (7, Turn(3)));
    }

    #[test]
    fn the_top_left_corner_goes_round_clockwise() {
        let corner = [0.0, 0.0, 10.0, 20.0];
        assert_eq!(Turn(0).area(corner, PAGE), corner);
        assert_eq!(Turn(1).area(corner, PAGE), [780.0, 0.0, 800.0, 10.0]);
        assert_eq!(Turn(2).area(corner, PAGE), [590.0, 780.0, 600.0, 800.0]);
        assert_eq!(Turn(3).area(corner, PAGE), [0.0, 590.0, 20.0, 600.0]);
    }

    #[test]
    fn a_page_on_its_side_swaps_its_sides() {
        assert_eq!(Turn(1).size(PAGE), (800.0, 600.0));
        assert_eq!(Turn(2).size(PAGE), PAGE);
    }
}
