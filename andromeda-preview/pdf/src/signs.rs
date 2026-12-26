//! Signs that a file tells in the code of their font and not in Unicode.

use std::collections::HashMap;

/// The Symbol font from its code 0x20 on; a space where it has none.
const SYMBOL: &str = "\u{20}!∀#∃%&∋()∗+,−./0123456789:;<=>?≅ΑΒΧΔΕΦΓΗΙϑΚΛΜΝΟΠΘΡΣΤΥςΩΞΨΖ[∴]⊥_\u{203e}αβχδεφγηιϕκλμνοπθρστυϖωξψζ{|}∼";
/// And from 0xa0 on.
const HIGHER: &str = "€ϒ′≤⁄∞ƒ♣♦♥♠↔←↑→↓°±″≥×∝∂•÷≠≡≈…⏐⎯↵ℵℑℜ℘⊗⊕∅∩∪⊃⊇⊄⊂⊆∈∉∠∇®©™∏√⋅¬∧∨⇔⇐⇑⇒⇓◊〈®©™∑⎛⎜⎝⎡⎢⎣⎧⎨⎩⎪\u{20}〉∫⌠⎮⌡⎞⎟⎠⎤⎥⎦⎫⎬⎭";

pub(crate) fn symbol() -> HashMap<u32, String> {
    let both = (0x20..).zip(SYMBOL.chars()).chain((0xa0..).zip(HIGHER.chars()));
    both.filter(|(c, t)| *c == 0x20 || *t != ' ').map(|(c, t)| (c, t.to_string())).collect()
}

/// What Windows keeps where Unicode has only controls.
const WINDOWS: [(u32, char); 27] = [
    (0x80, '€'), (0x82, '‚'), (0x83, 'ƒ'), (0x84, '„'), (0x85, '…'), (0x86, '†'), (0x87, '‡'), (0x88, 'ˆ'), (0x89, '‰'), (0x8a, 'Š'), (0x8b, '‹'),
    (0x8c, 'Œ'), (0x8e, 'Ž'), (0x91, '‘'), (0x92, '’'), (0x93, '“'), (0x94, '”'), (0x95, '•'), (0x96, '–'), (0x97, '—'), (0x98, '˜'), (0x99, '™'),
    (0x9a, 'š'), (0x9b, '›'), (0x9c, 'œ'), (0x9e, 'ž'), (0x9f, 'Ÿ'),
];

/// Turns what a file says in the code of Windows or of the Symbol font into the letter it means.
pub(crate) fn mend(says: &mut HashMap<u32, String>, base: &str) {
    let base = base.to_lowercase();
    // Its signs stay where they are: Word knows them there.
    let kept = ["wingding", "webding"].iter().any(|k| base.contains(k));
    let known = base.contains("symbol").then(symbol);
    for text in says.values_mut() {
        let odd = |c: char| matches!(u32::from(c), 0x80..=0x9f | 0xf020..=0xf0ff);
        if !text.contains(odd) {
            continue;
        }
        *text = text.chars().map(|c| match u32::from(c) {
            n @ 0x80..=0x9f => WINDOWS.iter().find(|w| w.0 == n).map_or(c, |w| w.1),
            n @ 0xf020..=0xf0ff if !kept => {
                known.as_ref().and_then(|k| k.get(&(n - 0xf000))).and_then(|t| t.chars().next()).or(match n {
                    0xf0b7 => Some('•'),
                    0xf0a7 => Some('▪'),
                    0xf0a8 => Some('◻'),
                    0xf0d8 => Some('➢'),
                    0xf0fc => Some('✓'),
                    _ => None,
                }).unwrap_or(c)
            }
            _ => c,
        }).collect();
    }
}

/// The joined letters and quotes of a font that TeX drew, whose letters have no names: by the places its fonts keep them in.
pub(crate) fn tex(says: &mut HashMap<u32, String>, names: &HashMap<u32, String>) {
    const LOW: [(u32, &str); 5] = [(11, "ff"), (12, "fi"), (13, "fl"), (14, "ffi"), (15, "ffl")];
    const HIGH: [(u32, &str); 12] = [
        (16, "“"), (17, "”"), (18, "„"), (19, "«"), (20, "»"), (21, "–"), (22, "—"), (27, "ff"), (28, "fi"), (29, "fl"), (30, "ffi"), (31, "ffl"),
    ];
    for (c, t) in LOW.into_iter().chain(HIGH) {
        if names.contains_key(&c) && !says.contains_key(&c) {
            says.insert(c, t.into());
        }
    }
}

/// The font keeps its signs at codes of its own, and Word knows them by those.
pub(crate) fn own(family: &str) -> Option<&'static str> {
    let name = family.to_lowercase().replace([' ', '-', '_'], "");
    ["Wingdings 3", "Wingdings 2", "Wingdings", "Webdings"].into_iter().find(|k| name.contains(&k.to_lowercase().replace(' ', "")))
}

/// Fonts from before Unicode whose letters can't be told yet: what the file says is no word.
pub(crate) fn untold(family: &str) -> bool {
    let name = family.to_lowercase().replace([' ', '-', '_'], "");
    ["akruti", "krutidev", "dvtt", "dvbtt", "dvmett", "ttyogesh", "ttsurekh", "shreedev", "shreelipi", "chanakya", "walkman", "shusha", "agradev", "aps-dv"].iter().any(|k| name.contains(&k.replace('-', "")))
}
