//! Which kind of script text is in: Office files name one font for letters like these, one for scripts whose letters
//! join, and one for those of East Asia.

use crate::edit::layout::{ideograph, right_to_left};
use crate::office::page::{Look, complex};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Plain,
    /// Devanagari, Arabic, Thai and the like.
    Joining,
    /// Chinese, Japanese and Korean.
    Wide,
}

fn wide(c: char) -> bool {
    ideograph(c) || matches!(u32::from(c), 0x1100..=0x11ff | 0x3000..=0x303f | 0x3130..=0x318f | 0xac00..=0xd7af | 0xff00..=0xffef)
}

fn kind(c: char) -> Option<Kind> {
    if complex(c) {
        Some(Kind::Joining)
    } else if wide(c) {
        Some(Kind::Wide)
    } else if c.is_alphanumeric() {
        Some(Kind::Plain)
    } else {
        // A space or a sign goes with what is before it.
        None
    }
}

/// The first script that a text has letters of.
#[must_use]
pub fn of(text: &str) -> Kind {
    text.chars().find_map(kind).unwrap_or(Kind::Plain)
}

#[must_use]
pub fn back(text: &str) -> bool {
    text.chars().any(right_to_left)
}

/// The text in parts that are each of one script.
#[must_use]
pub fn parts(text: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let (mut from, mut now) = (0, None);
    for (i, c) in text.char_indices() {
        let Some(k) = kind(c) else { continue };
        if now.is_some_and(|n| n != k) {
            out.push(&text[from..i]);
            from = i;
        }
        now = Some(k);
    }
    if from < text.len() {
        out.push(&text[from..]);
    }
    out
}

/// A font that has the letters of a text whose own font may not be on the next computer.
#[must_use]
pub fn family(text: &str, look: &Look) -> &'static str {
    let serif = matches!(look.family.as_str(), "Times New Roman" | "Cambria" | "Georgia" | "Garamond");
    for c in text.chars() {
        return match u32::from(c) {
            0x0590..=0x06ff | 0x0750..=0x08ff => if serif { "Times New Roman" } else { "Arial" },
            0x0700..=0x074f => "Estrangelo Edessa",
            0x0900..=0x097f => if look.nepali.is_empty() { crate::office::shape::SANS } else { look.nepali },
            0x0980..=0x0dff => "Nirmala UI",
            0x0e00..=0x0e7f => "Leelawadee UI",
            0x0e80..=0x0eff | 0x1780..=0x17ff => "Leelawadee UI",
            0x0f00..=0x0fff => "Microsoft Himalaya",
            0x1000..=0x109f => "Myanmar Text",
            0x3040..=0x30ff => if serif { "MS Mincho" } else { "MS Gothic" },
            0x1100..=0x11ff | 0x3130..=0x318f | 0xac00..=0xd7af => if serif { "Batang" } else { "Malgun Gothic" },
            0x3400..=0x9fff if !text.chars().any(|c| matches!(u32::from(c), 0x3040..=0x30ff | 0xac00..=0xd7af)) => if serif { "SimSun" } else { "Microsoft YaHei" },
            _ => continue,
        };
    }
    "Arial"
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn each_part_has_one_script() {
        assert_eq!(parts("Total जम्मा 12, रु."), ["Total ", "जम्मा ", "12, ", "रु."]);
        assert_eq!(parts("  "), ["  "]);
        assert_eq!(parts("漢字 and kana"), ["漢字 ", "and kana"]);
        assert_eq!(of("(नेपाल)"), Kind::Joining);
    }
}
