//! What comes after "2.", "(b)", "iv)" or "१." in a list.

/// The number that comes `on` places after `text`, written the same way; none for a bullet. `before` is the number above
/// it, when there is one: "v." after "u." is a letter, after "iv." a number.
#[must_use]
pub fn after(text: &str, before: Option<&str>, on: usize) -> Option<String> {
    let (head, inner, tail) = parted(text)?;
    let above = before.and_then(parted).map(|b| b.1);
    let next = |inner: &str| -> Option<String> { value(inner, above).and_then(|v| said(inner, v.0.checked_add(u32::try_from(on).ok()?)?, v.1)) };
    Some(format!("{head}{}{tail}", next(inner)?))
}

fn parted(text: &str) -> Option<(&str, &str, &str)> {
    let inner = text.trim_start_matches(['(', '[']).trim_end_matches(['.', ')', ']', ':', '\u{964}', '-']);
    if inner.is_empty() || inner.contains(char::is_whitespace) {
        return None;
    }
    let from = text.find(inner)?;
    Some((&text[..from], inner, &text[from + inner.len()..]))
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum How {
    /// Digits that start at this sign.
    Digits(char),
    Roman,
    /// The letters of an alphabet, in order.
    Letters(&'static str),
}

const LATIN: &str = "abcdefghijklmnopqrstuvwxyz";
const NEPALI: &str = "कखगघङचछजझञटठडढणतथदधनपफबभमयरलवशषसह";
const ROMAN: [(u32, &str); 9] = [(100, "c"), (90, "xc"), (50, "l"), (40, "xl"), (10, "x"), (9, "ix"), (5, "v"), (4, "iv"), (1, "i")];

fn roman(mut n: u32) -> String {
    let mut out = String::new();
    for (v, s) in ROMAN {
        while n >= v {
            out.push_str(s);
            n -= v;
        }
    }
    out
}

fn value(inner: &str, above: Option<&str>) -> Option<(u32, How)> {
    if let Some(first) = inner.chars().next().filter(|c| c.is_numeric()) {
        let zero = zero(first)?;
        let digit = |c: char| u32::from(c).checked_sub(u32::from(zero)).filter(|d| *d < 10);
        let n = inner.chars().try_fold(0u32, |n, c| n.checked_mul(10)?.checked_add(digit(c)?))?;
        return Some((n, How::Digits(zero)));
    }
    let small = inner.to_lowercase();
    let mut chars = small.chars();
    let one = chars.next().filter(|_| chars.next().is_none());
    let as_roman = || (1..200).find(|n| roman(*n) == small).map(|n| (n, How::Roman));
    let as_letter = || {
        let c = one?;
        let all = if c.is_ascii_lowercase() { LATIN } else { NEPALI };
        Some((u32::try_from(all.chars().position(|l| l == c)?).ok()? + 1, How::Letters(all)))
    };
    let Some(as_letter) = as_letter() else { return as_roman() };
    // "i." alone begins a list, "v." goes on from "iv.".
    match above {
        Some(above) if value(above, None).is_some_and(|a| a.1 != How::Roman && a.0 + 1 == as_letter.0) => Some(as_letter),
        Some(above) if as_roman().is_some_and(|r| roman(r.0 - 1) == above.to_lowercase()) => as_roman(),
        _ if small == "i" => as_roman(),
        _ => Some(as_letter),
    }
}

fn zero(c: char) -> Option<char> {
    const ZEROS: [char; 11] = ['0', '\u{660}', '\u{6f0}', '\u{966}', '\u{9e6}', '\u{a66}', '\u{ae6}', '\u{b66}', '\u{be6}', '\u{c66}', '\u{e50}'];
    ZEROS.into_iter().find(|z| u32::from(c).checked_sub(u32::from(*z)).is_some_and(|d| d < 10))
}

fn said(was: &str, n: u32, how: How) -> Option<String> {
    let large = was.chars().all(char::is_uppercase);
    let out = match how {
        How::Digits(zero) => {
            let digits = n.to_string().bytes().filter_map(|b| char::from_u32(u32::from(zero) + u32::from(b - b'0'))).collect::<String>();
            // "01" is followed by "02".
            let missing = if was.starts_with(zero) { was.chars().count().saturating_sub(digits.chars().count()) } else { 0 };
            std::iter::repeat_n(zero, missing).collect::<String>() + &digits
        }
        How::Roman => roman(n),
        How::Letters(all) => all.chars().nth(usize::try_from(n).ok()?.checked_sub(1)?)?.to_string(),
    };
    Some(if large { out.to_uppercase() } else { out })
}

#[cfg(test)]
mod tests {
    use super::after;

    #[test]
    fn numbers_go_on_the_way_they_are_written() {
        let next = |text: &str, before: Option<&str>| after(text, before, 1).unwrap_or_default();
        assert_eq!(next("2.", None), "3.");
        assert_eq!(next("9)", None), "10)");
        assert_eq!(next("09", None), "10");
        assert_eq!(next("(क)", None), "(ख)");
        assert_eq!(next("९.", None), "१०.");
        assert_eq!(next("C.", None), "D.");
        assert_eq!(next("i.", None), "ii.");
        assert_eq!(next("i.", Some("h.")), "j.");
        assert_eq!(next("v)", Some("iv)")), "vi)");
        assert_eq!(next("v)", Some("u)")), "w)");
        assert_eq!(next("IX.", None), "X.");
        assert_eq!(after("3.", None, 4).as_deref(), Some("7."));
        assert_eq!(after("•", None, 1), None);
        assert_eq!(after("z.", None, 1), None);
    }
}
