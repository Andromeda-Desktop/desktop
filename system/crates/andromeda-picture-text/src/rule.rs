//! The two readers: every line goes through the fast one, and the accurate Latin one reads it again where the fast one
//! is likely to be wrong.

/// Below this confidence the fast reading is not sure.
pub const SURE: f32 = 0.95;
/// A line read with less than this confidence is left out.
pub const KEPT: f32 = 0.5;
/// A picture with this many letters outside ASCII is in a language the fast reader gets wrong.
pub const ACCENTS: usize = 3;
/// So many lines are read by the fast reader before one of them is taken as it is: the picture's accents show in them.
pub const PROBE: usize = 8;

/// The letters of `text` outside ASCII.
pub fn accents(text: &str) -> usize {
    text.chars().filter(|c| c.is_alphabetic() && !c.is_ascii()).count()
}

/// Whether the accurate reader takes the line again; `accented`: the picture has `ACCENTS` letters or more so far.
pub fn again(confidence: f32, text: &str, accented: bool) -> bool {
    accented || confidence < SURE || text.chars().any(|c| c.is_ascii_digit())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_line_is_read_again_when_unsure_with_a_digit_or_in_an_accented_picture() {
        assert!(!again(0.95, "Open the file", false));
        assert!(again(0.949, "Open the file", false));
        assert!(again(1.0, "4.50", false));
        assert!(again(1.0, "Open", true));
        assert_eq!(accents("Zażółć 12 €…"), 4);
        assert_eq!(accents("plain - text"), 0);
    }
}
