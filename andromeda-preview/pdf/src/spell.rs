//! The same name in the other script: "Asha Rai" is आशा राई in a Nepali or Hindi file. Each letter of Devanagari has its
//! usual spellings in Latin letters, and others that people also use; a word matches when it can be read through them.

use std::ops::Range;

/// Another spelling of the words asked for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Like {
    pub at: Range<usize>,
    /// Every letter has its usual spelling; else it may well be another name.
    pub sure: bool,
}

/// How a letter is written in Latin letters, and how unusual that is.
type Ways = &'static [(&'static str, u8)];

/// A sound of a Devanagari word, and the place after the letters it is written with.
#[derive(Clone, Copy)]
struct Sound {
    ways: Ways,
    /// It may be written twice.
    twice: bool,
    after: usize,
    /// The next letter is not a sign on this one.
    whole: bool,
}

/// What Nepali writes onto a name.
const ENDINGS: [&str; 24] = [
    "को", "का", "की", "ले", "लाई", "लाइ", "बाट", "मा", "सँग", "संग", "सित", "द्वारा", "हरू", "हरु", "हरूको", "हरुको", "हरूले", "हरुले", "भन्दा", "देखि", "सम्म", "जी",
    "ज्यू", "कै",
];

const fn sign(c: char) -> bool {
    matches!(c, '\u{900}'..='\u{903}' | '\u{93a}'..='\u{93c}' | '\u{93e}'..='\u{94f}' | '\u{955}'..='\u{957}' | '\u{962}' | '\u{963}' | '\u{200c}' | '\u{200d}')
}

const fn old(c: char) -> bool {
    matches!(c, '\u{900}'..='\u{963}' | '\u{970}'..='\u{97f}' | '\u{200c}' | '\u{200d}')
}

const FIRST_A: Ways = &[("a", 0), ("u", 1), ("o", 1), ("e", 1), ("", 1)];
const LATER_A: Ways = &[("a", 0), ("", 0), ("u", 1), ("o", 1), ("e", 1)];

const fn consonant(c: char) -> Option<Ways> {
    Some(match c {
        'क' | '\u{958}' => &[("k", 0), ("c", 0), ("q", 1)],
        'ख' | '\u{959}' => &[("kh", 0), ("k", 1)],
        'ग' | '\u{95a}' => &[("g", 0)],
        'घ' => &[("gh", 0), ("g", 1)],
        'ङ' => &[("ng", 0), ("n", 0)],
        'च' => &[("ch", 0), ("c", 1)],
        'छ' => &[("chh", 0), ("ch", 0), ("x", 1)],
        'ज' | '\u{95b}' => &[("j", 0), ("z", 0), ("g", 1)],
        'झ' => &[("jh", 0), ("j", 1), ("z", 1)],
        'ञ' => &[("n", 0), ("ny", 0), ("yn", 1)],
        'ट' => &[("t", 0)],
        'ठ' => &[("th", 0), ("t", 1)],
        'ड' => &[("d", 0), ("r", 1)],
        '\u{95c}' => &[("d", 0), ("r", 0)],
        'ढ' | '\u{95d}' => &[("dh", 0), ("rh", 0), ("d", 1)],
        'ण' | 'न' | '\u{929}' => &[("n", 0)],
        'त' => &[("t", 0), ("th", 1)],
        'थ' => &[("th", 0), ("t", 1)],
        'द' => &[("d", 0), ("dh", 1)],
        'ध' => &[("dh", 0), ("d", 1)],
        'प' => &[("p", 0)],
        'फ' | '\u{95e}' => &[("ph", 0), ("f", 0), ("p", 1)],
        'ब' => &[("b", 0), ("v", 1), ("w", 1)],
        'भ' => &[("bh", 0), ("b", 1), ("v", 1)],
        'म' => &[("m", 0)],
        'य' | '\u{95f}' => &[("y", 0), ("", 1), ("i", 1), ("e", 1)],
        'र' | '\u{931}' => &[("r", 0)],
        'ल' | 'ळ' | '\u{934}' => &[("l", 0)],
        'व' => &[("w", 0), ("v", 0), ("b", 0), ("u", 1), ("o", 1)],
        'श' | 'ष' => &[("sh", 0), ("s", 0)],
        'स' => &[("s", 0), ("sh", 1), ("c", 1)],
        'ह' => &[("h", 0), ("", 1)],
        _ => return None,
    })
}

/// The vowel of a sign or of a letter that stands alone.
const fn vowel(c: char) -> Option<Ways> {
    Some(match c {
        'अ' => &[("a", 0), ("u", 1), ("o", 1), ("e", 1)],
        'आ' | 'ा' => &[("a", 0), ("aa", 0), ("ah", 1)],
        'इ' | 'ई' | 'ि' | 'ी' => &[("i", 0), ("ee", 0), ("y", 0), ("ii", 0), ("ie", 1), ("ey", 1), ("e", 1)],
        'उ' | 'ऊ' | 'ु' | 'ू' => &[("u", 0), ("oo", 0), ("uu", 0), ("ou", 1), ("o", 1), ("w", 1)],
        'ऋ' | 'ृ' => &[("ri", 0), ("ru", 1), ("r", 1)],
        'ए' | 'े' => &[("e", 0), ("ey", 1), ("ay", 1), ("ai", 1), ("a", 1), ("ye", 1)],
        'ऐ' | 'ै' => &[("ai", 0), ("ay", 0), ("ei", 1), ("e", 1), ("i", 1)],
        'ओ' | 'ो' | 'ऑ' | 'ॉ' => &[("o", 0), ("oh", 1), ("u", 1), ("a", 1)],
        'औ' | 'ौ' => &[("au", 0), ("ou", 0), ("ao", 1), ("aw", 1), ("ow", 1), ("o", 1)],
        _ => return None,
    })
}

/// The sounds of the Devanagari word that starts at `from`.
fn sounds(text: &[char], from: usize, out: &mut Vec<Sound>) -> usize {
    let mut i = from;
    let mut first = true;
    let mut put = |ways: Ways, twice: bool, after: usize| {
        let whole = text.get(after).is_none_or(|c| !sign(*c));
        out.push(Sound { ways, twice, after, whole });
    };
    while i < text.len() && old(text[i]) {
        let c = text[i];
        let next = |n: usize| text.get(i + n).copied().unwrap_or(' ');
        let together = match (c, next(1), next(2)) {
            ('ज', '्', 'ञ') => Some::<Ways>(&[("gy", 0), ("gny", 0), ("jn", 0), ("jny", 0), ("g", 1), ("dny", 1)]),
            ('क', '्', 'ष') => Some::<Ways>(&[("ksh", 0), ("x", 0), ("ks", 0), ("chh", 0), ("ch", 1), ("kch", 1)]),
            _ => None,
        };
        let c = match (c, next(1)) {
            ('ड', '\u{93c}') => '\u{95c}',
            ('ढ', '\u{93c}') => '\u{95d}',
            _ => c,
        };
        let ways = together.or_else(|| consonant(c));
        if let Some(ways) = ways {
            i += if together.is_some() { 3 } else { 1 };
            if text.get(i) == Some(&'\u{93c}') {
                i += 1;
            }
            put(ways, true, i);
            let after = text.get(i).copied().unwrap_or(' ');
            if after == '\u{94d}' {
                i += 1;
            } else if vowel(after).is_none() || !sign(after) {
                put(if first && text.get(i).is_some_and(|c| old(*c)) { FIRST_A } else { LATER_A }, false, i);
            }
            first = false;
            continue;
        }
        i += 1;
        match c {
            '\u{901}' => put(&[("n", 0), ("", 0), ("m", 0), ("ng", 1)], false, i),
            '\u{902}' => put(&[("n", 0), ("m", 0), ("ng", 0), ("", 1)], false, i),
            '\u{903}' => put(&[("h", 0), ("", 0)], false, i),
            _ => {
                if let Some(ways) = vowel(c) {
                    put(ways, false, i);
                    first = false;
                }
            }
        }
    }
    i
}

/// A small Latin letter, without the signs of careful spellings.
fn latin(c: char) -> Option<char> {
    Some(match c {
        'a'..='z' => c,
        'A'..='Z' => c.to_ascii_lowercase(),
        'ā' | 'Ā' | 'á' | 'à' => 'a',
        'ī' | 'Ī' | 'í' => 'i',
        'ū' | 'Ū' | 'ú' => 'u',
        'ṭ' | 'Ṭ' => 't',
        'ḍ' | 'Ḍ' => 'd',
        'ṇ' | 'ñ' | 'ṅ' | 'Ṇ' => 'n',
        'ś' | 'Ś' | 'ṣ' | 'Ṣ' => 's',
        'ṃ' | 'ṁ' => 'm',
        'ḥ' => 'h',
        _ => return None,
    })
}

/// How a capital is called, in the letters `latin` knows: K.C. is के.सी. and ADB एडीबी.
const fn called(c: char) -> Option<&'static str> {
    const NAMES: [&str; 26] = [
        "e", "bi", "si", "di", "i", "ef", "ji", "ech", "ai", "je", "ke", "el", "em", "en", "o", "pi", "kyu", "ar", "es", "ti", "yu", "vi", "dablu", "eks", "vai", "jed",
    ];
    if c.is_ascii_uppercase() { Some(NAMES[(c as u8 - b'A') as usize]) } else { None }
}

/// The letter `i` is one of at most so many capitals that stand for themselves.
fn alone(text: &[char], i: usize, longest: usize) -> bool {
    let run = |step: isize| (1..6).take_while(move |n| i.checked_add_signed(step * n).and_then(|k| text.get(k)).is_some_and(|c| c.is_alphabetic()));
    let all = |step: isize| run(step).all(|n| i.checked_add_signed(step * n).is_some_and(|k| text[k].is_ascii_uppercase()));
    text[i].is_ascii_uppercase() && run(-1).count() + run(1).count() < longest && all(-1) && all(1)
}

const FAR: u8 = u8::MAX;

/// How far reading has come: for each number of Latin letters read, the least that was unusual.
fn step(reached: &mut Vec<u8>, letters: &[char], sound: &Sound, most: u8) -> bool {
    let mut next = vec![FAR; letters.len() + 1];
    for (at, &so_far) in reached.iter().enumerate().filter(|(_, r)| **r != FAR) {
        for (way, more) in sound.ways {
            let unusual = so_far.saturating_add(*more);
            if unusual > most || !letters[at..].iter().copied().take(way.len()).eq(way.chars()) {
                continue;
            }
            let to = at + way.len();
            next[to] = next[to].min(unusual);
            if sound.twice && !way.is_empty() && letters.get(to) == way.chars().last().as_ref() {
                next[to + 1] = next[to + 1].min(unusual);
            }
        }
    }
    *reached = next;
    reached.iter().any(|r| *r != FAR)
}

/// How unusual a spelling may be, by its letters; `None` when they are too few to tell.
const fn most(letters: usize) -> Option<u8> {
    match letters {
        0..=2 => None,
        3..=6 => Some(1),
        _ => Some(2),
    }
}

/// Short words read as many others.
const fn sure(unusual: u8, letters: usize) -> bool {
    unusual == 0 && letters > 4
}

/// The letters of Latin words; so many capitals that stand alone are read as they are called.
fn read(text: &[char], i: usize, longest: usize) -> Vec<char> {
    let name = called(text[i]).filter(|_| alone(text, i, longest));
    name.map_or_else(|| latin(text[i]).into_iter().collect(), |n| n.chars().collect())
}

/// Where a text says the words in the other script, or in the same one with its long and short vowels mixed up.
/// `apart(i)`: letter `i` ends a word though another letter follows, as in the cells of a table.
#[must_use]
pub fn likes(text: &[char], query: &str, apart: &dyn Fn(usize) -> bool) -> Vec<Like> {
    let query: Vec<char> = query.chars().collect();
    // Without their spaces: "Ram Bahadur" is also रामबहादुर.
    let asked: Vec<char> = query.iter().copied().filter(|c| c.is_alphanumeric() || old(*c)).collect();
    let mut out: Vec<Like> = Vec::new();
    let mut add = |more: Vec<Like>| {
        for one in more {
            if !out.iter().any(|o| o.at.start < one.at.end && one.at.start < o.at.end) {
                out.push(one);
            }
        }
    };
    if asked.is_empty() {
        return out;
    }
    if asked.iter().all(|c| latin(*c).is_some()) {
        let plain: Vec<char> = asked.iter().copied().filter_map(latin).collect();
        add(in_old(text, &plain, apart));
        // RAM KC is a word and two letters, ADB is three.
        for longest in [2, 5] {
            let called: Vec<char> = (0..query.len()).flat_map(|i| read(&query, i, longest)).collect();
            if called != plain {
                add(in_old(text, &called, apart));
            }
        }
    } else if asked.iter().all(|c| old(*c)) {
        for longest in [0, 2, 5] {
            add(in_latin(text, &asked, longest, apart));
        }
        add(mixed(text, &asked, apart));
    }
    out.sort_by_key(|l| l.at.start);
    out
}

/// Between words: a space, a dot, a new line, but not a comma or another sentence.
fn gap(text: &[char], mut at: usize) -> usize {
    let from = at;
    while at < text.len() && at < from + 4 && (text[at].is_whitespace() || matches!(text[at], '.' | '-' | '_')) {
        at += 1;
    }
    at
}

fn in_old(text: &[char], asked: &[char], apart: &dyn Fn(usize) -> bool) -> Vec<Like> {
    let Some(most) = most(asked.len()) else { return Vec::new() };
    let mut out: Vec<Like> = Vec::new();
    let mut at = 0;
    while at < text.len() {
        let starts = old(text[at]) && !sign(text[at]) && (at == 0 || !old(text[at - 1]) || apart(at - 1));
        if !starts {
            at += 1;
            continue;
        }
        let mut reached = vec![FAR; asked.len() + 1];
        reached[0] = 0;
        let mut word = at;
        let mut best: Option<(usize, u8)> = None;
        'words: loop {
            let mut all = Vec::new();
            let end = sounds(text, word, &mut all);
            for sound in &all {
                if !step(&mut reached, asked, sound, most) {
                    break 'words;
                }
                let unusual = reached[asked.len()];
                let rest = || text[sound.after..end].iter().collect::<String>();
                let ends = || sound.after == end || apart(sound.after - 1) || ENDINGS.contains(&rest().as_str());
                if unusual != FAR && sound.whole && best.is_none_or(|b| unusual <= b.1) && ends() {
                    best = Some((sound.after, unusual));
                }
            }
            let next = gap(text, end);
            if next == end || next >= text.len() || !old(text[next]) {
                break;
            }
            word = next;
        }
        if let Some((end, unusual)) = best {
            out.push(Like { at: at..end, sure: sure(unusual, asked.len()) });
            at = end;
        } else {
            at += 1;
        }
    }
    out
}

fn in_latin(text: &[char], asked: &[char], longest: usize, apart: &dyn Fn(usize) -> bool) -> Vec<Like> {
    const LONGEST: usize = 80;
    let mut all = Vec::new();
    sounds(asked, 0, &mut all);
    let mut out: Vec<Like> = Vec::new();
    let mut at = 0;
    let is = |i: usize| text.get(i).is_some_and(|c| latin(*c).is_some());
    let ends = |i: usize| !text.get(i + 1).is_some_and(|c| c.is_alphanumeric()) || apart(i);
    while at < text.len() {
        if !is(at) || (at > 0 && text[at - 1].is_alphanumeric() && !apart(at - 1)) {
            at += 1;
            continue;
        }
        // The letters from here on, over the spaces between words.
        let (mut letters, mut places) = (Vec::new(), Vec::new());
        let mut i = at;
        while letters.len() < LONGEST && is(i) {
            for c in read(text, i, longest) {
                letters.push(c);
                places.push(i);
            }
            i = if is(i + 1) { i + 1 } else { gap(text, i + 1) };
        }
        let mut reached = vec![FAR; letters.len() + 1];
        reached[0] = 0;
        let read = all.iter().all(|sound| step(&mut reached, &letters, sound, 2));
        let found = (1..=letters.len()).filter(|&n| read && reached[n] != FAR && places.get(n) != Some(&places[n - 1]) && ends(places[n - 1]) && most(n).is_some_and(|m| reached[n] <= m));
        if let Some(n) = found.min_by_key(|&n| (reached[n], letters.len() - n)) {
            let end = places[n - 1] + 1;
            out.push(Like { at: at..end, sure: sure(reached[n], n) });
            at = end;
        } else {
            at += 1;
        }
    }
    out
}

/// Letters of Devanagari that people write for each other.
const fn plain(c: char) -> char {
    match c {
        'ी' => 'ि',
        'ू' => 'ु',
        'ई' => 'इ',
        'ऊ' => 'उ',
        '\u{901}' => '\u{902}',
        'ष' => 'श',
        c => c,
    }
}

/// राइ for राई. The very same words are not of interest here.
fn mixed(text: &[char], asked: &[char], apart: &dyn Fn(usize) -> bool) -> Vec<Like> {
    let mut out = Vec::new();
    if asked.len() < 3 {
        return out;
    }
    let join = |c: &char| matches!(*c, '\u{200c}' | '\u{200d}');
    for at in 0..text.len() {
        if !old(text[at]) || sign(text[at]) || (at > 0 && old(text[at - 1]) && !apart(at - 1)) {
            continue;
        }
        let (mut i, mut same) = (at, true);
        let mut last = at;
        let all = asked.iter().filter(|c| !join(c)).all(|want| {
            while text.get(i).is_some_and(join) {
                i += 1;
            }
            if text.get(i).is_some_and(|c| !old(*c)) {
                i = gap(text, i);
            }
            let Some(&c) = text.get(i) else { return false };
            same &= c == *want;
            i += 1;
            last = i;
            plain(c) == plain(*want)
        });
        let end = (last..text.len()).find(|&i| !old(text[i])).unwrap_or(text.len());
        let rest: String = text[last..end].iter().collect();
        if all && !same && (rest.is_empty() || ENDINGS.contains(&rest.as_str())) {
            out.push(Like { at: at..last, sure: true });
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn all(text: &str, query: &str) -> Vec<(String, bool)> {
        let text: Vec<char> = text.chars().collect();
        likes(&text, query, &|_| false).into_iter().map(|l| (text[l.at].iter().collect(), l.sure)).collect()
    }

    fn sure(latin: &str, old: &str) {
        assert_eq!(all(&format!("यो {old} हो"), latin), [(old.to_owned(), true)], "{latin} in Nepali");
        assert_eq!(all(&format!("Dear {latin}, hello"), old), [(latin.to_owned(), true)], "{old} in English");
    }

    #[test]
    fn names_are_found_in_the_other_script() {
        for (latin, old) in [
            ("Asha Rai", "आशा राई"),
            ("Mohan Thapa", "मोहन थापा"),
            ("Shrestha", "श्रेष्ठ"),
            ("Adhikari", "अधिकारी"),
            ("Laxmi Gyawali", "लक्ष्मी ज्ञवाली"),
            ("Lakshmi", "लक्ष्मी"),
            ("Bhattarai", "भट्टराई"),
            ("Pokharel", "पोखरेल"),
            ("Pokhrel", "पोखरेल"),
            ("Gurung", "गुरुङ"),
            ("Tamang", "तामाङ"),
            ("Krishna", "कृष्ण"),
            ("Bishwa", "विश्व"),
            ("Vishwa", "विश्व"),
            ("Poudel", "पौडेल"),
            ("Paudel", "पौडेल"),
            ("Singh", "सिंह"),
            ("Chhetri", "क्षेत्री"),
            ("Yadav", "यादव"),
            ("Kumari", "कुमारी"),
            ("Bina K.C", "बिना के.सी"),
            ("Bina KC", "विना केसी"),
            ("ADB Nepal", "एडीबी नेपाल"),
            ("Amit Sharma", "अमित शर्मा"),
        ] {
            sure(latin, old);
        }
    }

    #[test]
    fn a_name_may_be_one_word_or_two_and_carry_an_ending() {
        assert_eq!(all("रामबहादुर थापाको घर", "Ram Bahadur Thapa"), [("रामबहादुर थापा".to_owned(), true)]);
        assert_eq!(all("राम बहादुर थापाले भने", "Rambahadur Thapa"), [("राम बहादुर थापा".to_owned(), true)]);
        assert_eq!(all("Ram Bahadur Thapa's house", "रामबहादुर थापा"), [("Ram Bahadur Thapa".to_owned(), true)]);
        assert_eq!(all("आशा राइलाई", "आशा राई"), [("आशा राइ".to_owned(), true)]);
    }

    #[test]
    fn what_may_be_another_name_is_not_sure() {
        assert_eq!(all("यो राई हो", "Rai"), [("राई".to_owned(), false)]);
        assert_eq!(all("MOHAN THAPA", "मोहन थापा"), [("MOHAN THAPA".to_owned(), true)]);
        assert_eq!(all("RAM KC", "राम केसी"), [("RAM KC".to_owned(), true)]);
        assert_eq!(all("दिपक थापा", "Dheepak Thapa"), [("दिपक थापा".to_owned(), false)]);
        for (text, words) in [("आशा गरौँ", "Asha Rai"), ("मोहनी थापा", "Mohan Thapa"), ("यो घर हो", "Mohan"), ("Roshan went", "आशा राई"), ("थापाथली", "Thapa")] {
            assert_eq!(all(text, words), [], "{words}");
        }
    }
}
