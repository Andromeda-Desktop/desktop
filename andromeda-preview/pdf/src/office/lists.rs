//! Lists that count by themselves. A number is left to Word only when it comes out as the page has it.

use crate::office::xml::{told, twips};
use std::fmt::Write as _;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Count {
    Bullet,
    Decimal,
    /// Nepali and Hindi digits.
    Devanagari,
    Small,
    Large,
    SmallRoman,
    LargeRoman,
}

impl Count {
    const fn name(self) -> &'static str {
        match self {
            Self::Bullet => "bullet",
            Self::Decimal => "decimal",
            Self::Devanagari => "hindiNumbers",
            Self::Small => "lowerLetter",
            Self::Large => "upperLetter",
            Self::SmallRoman => "lowerRoman",
            Self::LargeRoman => "upperRoman",
        }
    }
}

#[derive(Clone, Debug)]
struct List {
    count: Count,
    before: String,
    after: String,
    look: String,
    /// Where its lines begin, its sign, and the text after that.
    at: [f64; 3],
    first: usize,
    last: usize,
}

#[derive(Default)]
pub struct Lists {
    all: Vec<List>,
}

fn roman(text: &str) -> Option<usize> {
    let worth = |c: char| Some(match c.to_ascii_lowercase() { 'i' => 1, 'v' => 5, 'x' => 10, 'l' => 50, 'c' => 100, _ => return None });
    let all: Vec<usize> = text.chars().map(worth).collect::<Option<_>>()?;
    let sum = all.iter().enumerate().fold(0_i64, |n, (i, v)| {
        let v64 = i64::try_from(*v).unwrap_or(0);
        if all.get(i + 1).is_some_and(|next| next > v) { n - v64 } else { n + v64 }
    });
    let sum = usize::try_from(sum).ok().filter(|n| *n > 0)?;
    (as_roman(sum) == text.to_ascii_lowercase()).then_some(sum)
}

fn as_roman(mut n: usize) -> String {
    let mut out = String::new();
    for (worth, sign) in [(100, "c"), (90, "xc"), (50, "l"), (40, "xl"), (10, "x"), (9, "ix"), (5, "v"), (4, "iv"), (1, "i")] {
        while n >= worth && out.len() < 40 {
            out.push_str(sign);
            n -= worth;
        }
    }
    out
}

/// All that a number may be: "i" is a letter and a Roman one.
fn values(core: &str) -> Vec<(Count, usize)> {
    let mut out = Vec::new();
    if core.is_empty() || core.len() > 24 {
        return out;
    }
    if core.chars().all(|c| c.is_ascii_digit()) && !(core.len() > 1 && core.starts_with('0')) {
        out.extend(core.parse().ok().filter(|n| *n < 30_000).map(|n| (Count::Decimal, n)));
    }
    if core.chars().all(|c| ('०'..='९').contains(&c)) && !core.starts_with('०') {
        let n = core.chars().fold(0_usize, |n, c| n.saturating_mul(10).saturating_add((u32::from(c) - 0x966) as usize));
        if n < 30_000 {
            out.push((Count::Devanagari, n));
        }
    }
    let (small, large) = (core.chars().all(|c| c.is_ascii_lowercase()), core.chars().all(|c| c.is_ascii_uppercase()));
    if small || large {
        if core.len() == 1 {
            let n = usize::from(core.as_bytes()[0].to_ascii_lowercase() - b'a') + 1;
            out.push((if small { Count::Small } else { Count::Large }, n));
        }
        if let Some(n) = roman(core) {
            out.push((if small { Count::SmallRoman } else { Count::LargeRoman }, n));
        }
    }
    out
}

impl Lists {
    /// The list that an item goes into, and none when Word could not count it as the page does.
    pub fn item(&mut self, sign: &str, look: &str, at: [f64; 3], cell: bool) -> Option<usize> {
        let sign = sign.trim();
        if at[2] - at[1] < 1.0 {
            return None;
        }
        // The end of the number may lie elsewhere from item to item, its other places not.
        let near = |a: &[f64; 3], b: &[f64; 3]| a.iter().zip(b).all(|(a, b)| (a - b).abs() < 2.5);
        let begins = |a: &[f64; 3], b: &[f64; 3]| (a[0] - b[0]).abs() < 2.5 && (a[2] - b[2]).abs() < 2.5;
        let from = sign.find(char::is_alphanumeric);
        let Some(from) = from else {
            let mut signs = sign.chars();
            let (Some(_), None) = (signs.next(), signs.next()) else { return None };
            if let Some(i) = self.all.iter().rposition(|l| l.count == Count::Bullet && l.after == sign && l.look == look && near(&l.at, &at)) {
                return Some(i + 1);
            }
            self.all.push(List { count: Count::Bullet, before: String::new(), after: sign.to_owned(), look: look.to_owned(), at, first: 1, last: 1 });
            return Some(self.all.len());
        };
        let to = sign.rfind(char::is_alphanumeric).map_or(sign.len(), |i| i + sign[i..].chars().next().map_or(1, char::len_utf8));
        let (before, core, after) = (&sign[..from], &sign[from..to], &sign[to..]);
        let values = values(core);
        // The one that goes on where a list like it stopped.
        if core.chars().any(|c| ('०'..='९').contains(&c)) {
            // Not every program counts in Nepali digits: there it would say 1 for १.
            return None;
        }
        for (count, n) in &values {
            if let Some(i) = self.all.iter().rposition(|l| l.count == *count && l.before == before && l.after == after && begins(&l.at, &at))
                && self.all[i].last + 1 == *n
            {
                self.all[i].last = *n;
                return Some(i + 1);
            }
        }
        let (count, first) = *values.iter().find(|v| v.1 == 1).or(values.first())?;
        // A number alone in a cell is a figure, and nothing to count.
        if cell && after.is_empty() && before.is_empty() {
            return None;
        }
        self.all.push(List { count, before: before.to_owned(), after: after.to_owned(), look: look.to_owned(), at, first, last: first });
        Some(self.all.len())
    }

    /// The lists as Word keeps them.
    #[must_use]
    pub fn told(&self) -> String {
        let mut out = String::new();
        for (i, l) in self.all.iter().enumerate() {
            let first = twips(l.at[1] - l.at[0]);
            let first = if first < 0 { format!("w:hanging=\"{}\"", -first) } else { format!("w:firstLine=\"{first}\"") };
            let text = if l.count == Count::Bullet { l.after.clone() } else { format!("{}%1{}", l.before, l.after) };
            let _ = write!(
                out, "<w:abstractNum w:abstractNumId=\"{i}\"><w:multiLevelType w:val=\"singleLevel\"/><w:lvl w:ilvl=\"0\"><w:start w:val=\"{}\"/><w:numFmt w:val=\"{}\"/><w:lvlText w:val=\"{}\"/><w:lvlJc w:val=\"left\"/>\
                <w:pPr><w:tabs><w:tab w:val=\"num\" w:pos=\"{}\"/></w:tabs><w:ind w:left=\"{}\" {first}/></w:pPr>{}</w:lvl></w:abstractNum>",
                l.first, l.count.name(), told(&text), twips(l.at[2]), twips(l.at[0]), l.look
            );
        }
        for i in 0..self.all.len() {
            let _ = write!(out, "<w:num w:numId=\"{}\"><w:abstractNumId w:val=\"{i}\"/></w:num>", i + 1);
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_list_counts_as_the_page_does_or_not_at_all() {
        let mut l = Lists::default();
        let mut item = |s: &str| l.item(s, "", [36.0, 18.0, 36.0], false);
        assert_eq!([item("1."), item("2."), item("3.")], [Some(1); 3]);
        // Five after three is a list of its own that starts there.
        assert_eq!(item("5."), Some(2));
        assert_eq!([item("h)"), item("i)"), item("j)")], [Some(3); 3]);
        assert_eq!([item("i)"), item("ii)")], [Some(4); 2]);
        // Not every program sets Nepali digits by itself: they are written as they stand.
        assert_eq!([item("१."), item("२.")], [None; 2]);
        assert_eq!([item("•"), item("•")], [Some(5); 2]);
        assert_eq!(item("1.2.3"), None);
        assert_eq!(item("007"), None);
    }

    #[test]
    fn roman_numbers() {
        assert_eq!(roman("xiv"), Some(14));
        assert_eq!(roman("iiii"), None);
        assert_eq!(roman("mix"), None);
    }
}
