//! Pages whose Nepali is stored as Latin letters, for the fonts from before Unicode: which of a document's fonts are
//! such ones, and the page's letters as it shows them.

use crate::select::Area;
use andromeda_pdf::legacy::{self, Keys};
use std::collections::HashMap;

/// So many words of a font say enough about it.
const ENOUGH: usize = 400;

#[derive(Default)]
struct Seen {
    text: String,
    words: usize,
    keys: Option<Keys>,
}

/// What the pages read so far say about the document's fonts.
#[derive(Default)]
pub struct Old {
    fonts: HashMap<String, Seen>,
    /// One of them is an old Nepali font for certain.
    any: bool,
}

/// A page's letters: `starts` says of each whether it can be parted from the one before it.
pub struct Shown {
    pub text: String,
    pub boxes: Vec<Area>,
    pub starts: Vec<bool>,
}

fn join(a: Area, b: Area) -> Area {
    if b[2] <= b[0] || b[3] <= b[1] {
        return a;
    }
    if a[2] <= a[0] || a[3] <= a[1] {
        return b;
    }
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

impl Old {
    /// Learns from a page's `text` which of the fonts of its `runs` (their names and letters) are old ones, and gives
    /// how each letter is stored; none when no font is one.
    pub fn keys(&mut self, text: &[char], runs: &[(String, std::ops::Range<usize>)]) -> Option<Vec<Option<Keys>>> {
        let mut here: HashMap<&str, String> = HashMap::new();
        for (font, run) in runs {
            if self.fonts.get(font.as_str()).is_none_or(|seen| seen.words < ENOUGH) {
                let said = here.entry(font).or_default();
                said.extend(&text[run.clone()]);
                said.push(' ');
            }
        }
        let mut unsure = Vec::new();
        for (font, said) in here {
            let seen = self.fonts.entry(font.to_owned()).or_default();
            seen.text.push_str(&said);
            let found = legacy::keys(&seen.text, legacy::named(font));
            seen.words = found.words;
            if found.sure() {
                self.any = true;
                seen.keys = Some(found.keys);
            } else {
                unsure.push((font, found));
            }
        }
        for (font, found) in unsure {
            let any = self.any;
            if let Some(seen) = self.fonts.get_mut(font) {
                // Too few words to tell: by its name, or because it looks like them beside one that is one.
                let alike = any && legacy::odd(&seen.text) * 3 >= found.words.max(1);
                seen.keys = legacy::named(font).or_else(|| alike.then_some(found.keys));
            }
        }
        for seen in self.fonts.values_mut().filter(|seen| seen.words >= ENOUGH) {
            seen.text = String::new();
        }
        let mut keys: Vec<Option<Keys>> = vec![None; text.len()];
        for (font, run) in runs {
            keys[run.clone()].fill(self.fonts.get(font.as_str()).and_then(|seen| seen.keys));
        }
        keys.iter().any(Option::is_some).then_some(keys)
    }
}

/// The letters as the page shows them, when `keys` says how each is stored.
pub fn read(page: &Shown, keys: &[Option<Keys>]) -> Shown {
    let text: Vec<char> = page.text.chars().collect();
    let Shown { boxes, starts, .. } = page;
    let mut out = Shown { text: String::new(), boxes: Vec::new(), starts: Vec::new() };
    let mut from = 0;
    while from < text.len() {
        let to = (from..text.len()).find(|&i| keys[i] != keys[from]).unwrap_or(text.len());
        if let Some(keys) = keys[from] {
            legacy::syllables(text[from..to].iter().copied(), keys, |shown, codes| {
                let area = boxes[from + codes.start..from + codes.end].iter().copied().reduce(join).unwrap_or_default();
                for (i, c) in shown.chars().enumerate() {
                    out.text.push(c);
                    out.boxes.push(area);
                    out.starts.push(i == 0);
                }
            });
        } else {
            out.text.extend(&text[from..to]);
            out.boxes.extend(&boxes[from..to]);
            out.starts.extend(&starts[from..to]);
        }
        from = to;
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn page(old: &mut Old, runs: &[(&str, &str)]) -> Option<Shown> {
        let mut text = Vec::new();
        let mut placed = Vec::new();
        for (font, said) in runs {
            let from = text.len();
            text.extend(said.chars());
            placed.push(((*font).to_owned(), from..text.len()));
        }
        let boxes: Vec<Area> = (0_u8..).take(text.len()).map(|i| [f64::from(i), 0.0, f64::from(i) + 1.0, 1.0]).collect();
        let keys = old.keys(&text, &placed)?;
        Some(read(&Shown { text: text.iter().collect(), starts: vec![true; text.len()], boxes }, &keys))
    }

    #[test]
    fn nepali_beside_english_reads_as_it_shows() {
        let mut old = Old::default();
        let shown = page(&mut old, &[("Preeti", "lj1fg "), ("Myriad", "www.dhm.gov.np;")]).unwrap();
        assert_eq!(shown.text, "विज्ञान www.dhm.gov.np;");
        assert_eq!(shown.boxes[..2], [[0.0, 0.0, 2.0, 1.0]; 2]);
        assert_eq!(shown.starts[..4], [true, false, true, false]);
    }

    #[test]
    fn a_font_of_any_name_is_known_by_its_words() {
        let mut old = Old::default();
        assert!(page(&mut old, &[("Unheard", "lzj")]).is_none());
        assert_eq!(page(&mut Old::default(), &[("Heading", "cfof]hgf"), (" ", " "), ("Text", "g]kfn ;/sf/ ljefu")]).unwrap().text, "आयोजना नेपाल सरकार विभाग");
        assert_eq!(page(&mut old, &[("Unheard", "g]kfn ;/sf/ sf] sfof{no")]).unwrap().text, "नेपाल सरकार को कार्यालय");
        assert_eq!(page(&mut old, &[("Heading", "cfof]hgf")]).unwrap().text, "आयोजना");
        assert!(page(&mut old, &[("Times", "An ordinary line of text, with [a note] in it; and more.")]).is_none());
    }
}
