//! Cambria Math's numbers, for a computer without it or another math font: the widths of its
//! letters and how far it moves scripts and fractions, measured in PDFs Word wrote. Its letters
//! are drawn in a text face that looks like them.

use super::C;

/// The italic letters a to z, in thousandths of the em (`h` as its neighbours have it).
const ITALIC: [u16; 26] =
    [557, 539, 460, 580, 496, 550, 612, 576, 317, 359, 552, 316, 838, 574, 533, 558, 539, 476, 462, 395, 574, 544, 739, 532, 560, 483];

/// How much wider than that the letters made for scripts are, at their smaller size.
const SCRIPT: f32 = 1.1;

/// The width of `c` in ems, in its form for script level `level`.
pub(super) fn width(c: char, italic: bool, level: u8) -> Option<f32> {
    let w = match c {
        'a'..='z' if italic => {
            let w = ITALIC.get(c as usize - 'a' as usize).copied()?;
            return Some(f32::from(w) / 1000.0 * if level > 0 { SCRIPT } else { 1.0 });
        }
        '0'..='9' => match level {
            0 => 554,
            1 => 579,
            _ => 595,
        },
        '(' | ')' => 415,
        '+' | '−' | '=' | '±' | '<' | '>' | '≤' | '≥' | '≠' | '×' => 747,
        '∙' | '⋅' => 247,
        'π' if italic => 593,
        _ => return None,
    };
    Some(w as f32 / 1000.0)
}

/// How much further out than its width an italic letter's superscript stands, and how much
/// further in its subscript: its slant and the cut of its corners. In ems.
pub(super) const SUPERSCRIPT_OUT: f32 = 0.051;
pub(super) const SUBSCRIPT_IN: f32 = 0.018;
/// The room an italic letter's slant takes before an upright sign.
pub(super) const ITALIC_ROOM: f32 = 0.025;

/// How high the middle of its signs is, in ems.
pub(super) const SIGN_AXIS: f32 = 0.27;

/// A constant of its `MATH` table, in ems, where it was measured.
pub(super) fn constant(c: C) -> Option<f32> {
    Some(match c {
        C::MathLeading => 0.146,
        C::SubscriptShiftDown => 0.208,
        C::SuperscriptShiftUp => 0.3646,
        C::SubSuperscriptGapMin => 0.153,
        C::SuperscriptBottomMaxWithSubscript => 0.347,
        C::SpaceAfterScript => 0.042,
        C::AxisHeight => 0.2856,
        C::FractionNumeratorShiftUp => 0.594,
        C::FractionDenominatorShiftDown => 0.5,
        C::FractionNumeratorDisplayStyleShiftUp => 0.754,
        C::FractionDenominatorDisplayStyleShiftDown => 0.6625,
        _ => return None,
    })
}
