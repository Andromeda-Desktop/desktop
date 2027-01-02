//! The look a cell prints and shows with, and what page breaks need to know about its text. The pages themselves are
//! drawn by `andromeda-sheet`.

use gridcraft_core::{CellRef, RangeRef, Value};
use gridcraft_model::{Color, ErrorPrintMode, PatternType, Sheet, Style, Underline, Workbook};

type Rgb = [u8; 3];

/// Space between a cell's edge and its text, in pixels.
pub const PAD_PX: f32 = 2.0;

/// How wide text is in a font, size in pixels and width in pixels.
pub type TextWidth = fn(&Style, &str) -> f32;

static TEXT_WIDTH: std::sync::OnceLock<TextWidth> = std::sync::OnceLock::new();

/// Says how text is measured, once. Without it a width is guessed.
pub fn set_text_width(measure: TextWidth) {
    let _ = TEXT_WIDTH.set(measure);
}

pub(super) fn text_width(style: &Style, text: &str) -> f32 {
    TEXT_WIDTH.get().map_or_else(|| text.chars().count() as f32 * style.font.size.clamp(1.0, 409.0) * 0.52 / super::PX_TO_PT, |measure| measure(style, text))
}

pub fn rgb_of(c: Color, wb: &Workbook) -> Option<Rgb> {
    c.resolve(&wb.theme)
}

/// The effective look of a cell: own style, table style, conditional formats.
pub struct Look {
    pub style: Style,
    pub fill: Option<Rgb>,
    pub cf: Option<crate::cf::CfLook>,
}

pub fn cell_look(wb: &Workbook, si: usize, sh: &Sheet, c: CellRef, cf: &mut crate::cf::CfCache) -> Look {
    let mut style = match sh.table_at(c) {
        Some(t) => crate::tables::table_cell_shown_style(wb, si, t, cf.table_edges(sh, t), c),
        None => wb.styles.get(sh.style_id(c)).clone(),
    };
    let cfl = cf.look(wb, si, c);
    if let Some(st) = cfl.as_ref().and_then(|l| l.style.as_ref()) {
        if st.align.reading_order.is_some() {
            style.align.reading_order = st.align.reading_order;
        }
        if st.fill.pattern != PatternType::None {
            style.fill = st.fill;
        }
        if st.font.color != Color::Auto {
            style.font.color = st.font.color;
        }
        style.font.bold |= st.font.bold;
        style.font.italic |= st.font.italic;
        style.font.strike |= st.font.strike;
        if st.font.underline != Underline::None {
            style.font.underline = st.font.underline;
        }
        // In a differential style General means "not set" (#1163).
        if st.num_fmt.as_str() != "General" {
            style.num_fmt = st.num_fmt.clone();
        }
        for (dst, src) in [
            (&mut style.borders.left, st.borders.left),
            (&mut style.borders.right, st.borders.right),
            (&mut style.borders.top, st.borders.top),
            (&mut style.borders.bottom, st.borders.bottom),
        ] {
            if !src.is_none() {
                *dst = src;
            }
        }
    }
    let mut fill = match style.fill.pattern {
        PatternType::None => None,
        PatternType::Solid => rgb_of(style.fill.fg, wb),
        _ => {
            let fg = rgb_of(style.fill.fg, wb).unwrap_or([0, 0, 0]);
            let bg = rgb_of(style.fill.bg, wb).unwrap_or([255, 255, 255]);
            Some([0, 1, 2].map(|i| ((fg[i] as u16 + bg[i] as u16 * 3) / 4) as u8))
        }
    };
    if let Some(rgb) = cfl.as_ref().and_then(|l| l.scale_fill) {
        fill = Some(rgb);
    }
    Look { style, fill, cf: cfl }
}

/// Is a cell free for text to overflow into?
pub(super) fn empty_for_overflow(sh: &Sheet, c: CellRef, merges: &[RangeRef]) -> bool {
    sh.value_ref(c).is_none_or(|v| v.is_empty()) && !merges.iter().any(|m| m.contains(c))
}

/// Text that replaces the formatted value when printing or previewing a cell.
pub fn cell_print_text_override(wb: &Workbook, sh: &Sheet, c: CellRef, value: &Value) -> Option<String> {
    let error_text = match (value, sh.print.error_print_mode) {
        (Value::Error(_), Some(ErrorPrintMode::Blank)) => Some(""),
        (Value::Error(_), Some(ErrorPrintMode::Dash)) => Some("--"),
        (Value::Error(_), Some(ErrorPrintMode::Na)) => Some("#N/A"),
        _ => None,
    };
    if sh.show_formulas
        && (error_text.is_none() || sh.cell(c).is_some_and(|cell| cell.formula.is_some()) && !crate::display::formula_hidden(wb, sh, c))
    {
        return Some(crate::display::cell_text(wb, sh, c));
    }
    error_text.map(str::to_owned)
}
