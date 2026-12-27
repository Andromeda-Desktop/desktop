//! Text in XML.

/// Adds `text` with what XML keeps for itself told in its own way; what XML cannot hold is left out.
pub fn push(out: &mut String, text: &str) {
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\t' | '\n' => out.push(c),
            '\u{fffe}' | '\u{ffff}' => {}
            c if u32::from(c) < 0x20 => {}
            c => out.push(c),
        }
    }
}

#[must_use]
pub fn told(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    push(&mut out, text);
    out
}

/// Points in twentieths, as Word counts.
#[must_use]
#[allow(clippy::cast_possible_truncation)]
pub fn twips(points: f64) -> i64 {
    (points * 20.0).round() as i64
}

/// Points as drawings count them: 12,700 to one.
#[must_use]
#[allow(clippy::cast_possible_truncation)]
pub fn emu(points: f64) -> i64 {
    (points * 12_700.0).round() as i64
}
