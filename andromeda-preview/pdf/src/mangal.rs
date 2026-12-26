//! What the glyphs of Devanagari fonts are. A file from Word draws Nepali and Hindi well and still says something else:
//! it pairs the glyphs of a syllable with its letters one by one, though the sign i stands first and the r on top comes
//! last, so "सामाजिक" is stored with the j where the i is. The number of a glyph in its font does not lie. Most of
//! these fonts share one of two orders, and in the others the plain letters stand in the order of Unicode.

use std::collections::HashMap;
use std::sync::OnceLock;

/// Mangal and Kalimati: a glyph's number, and what it and those after it are.
const MANGAL: &str = "\
64 । ॥ ० १ २ ३ ४ ५ ६ ७ ८ ९ ॰ ऽ ॐ 80 ़ ् 85 ँ 89 र् 91 र् अ आ इ ई उ ऊ ऋ ऌ ऍ ऎ ए ऐ ऑ ऒ ओ औ ॠ ॡ \
    128 क ख ग घ ङ च छ ज झ ञ ट ठ ड ढ ण त थ द ध न प फ ब भ म य र ल ळ व श ष स ह क्ष ज्ञ क़ ख़ ग़ घ़ ङ़ च़ \
    छ़ ज़ झ़ ञ़ ट़ ठ़ ड़ ढ़ ण़ त़ थ़ द़ ध़ ऩ प़ फ़ ब़ भ़ म़ य़ ऱ ल़ ऴ व़ श़ ष़ स़ ह़ 200 क् ख् ग् घ् ङ् \
    च् छ् ज् झ् ञ् ट् ठ् ड् ढ् ण् त् थ् द् ध् न् प् फ् ब् भ् म् य् र् ल् ळ् व् श् ष् स् ह् क्ष् ज्ञ् \
    272 क्र ख्र ग्र घ्र ङ्र च्र छ्र ज्र झ्र ञ्र ट्र ठ्र ड्र ढ्र ण्र त्र थ्र द्र ध्र न्र प्र फ्र ब्र \
    भ्र म्र य्र र्र ल्र ळ्र व्र श्र ष्र स्र ह्र क्ष्र ज्ञ्र 344 क्र् ख्र् ग्र् घ्र् ङ्र् च्र् छ्र् \
    ज्र् झ्र् ञ्र् ट्र् ठ्र् ड्र् ढ्र् ण्र् त्र् थ्र् द्र् ध्र् न्र् प्र् फ्र् ब्र् भ्र् म्र् य्र् \
    371 ल्र् ळ्र् व्र् श्र् ष्र् स्र् ह्र् क्ष्र् ज्ञ्र् 387 ज़्र् 392 ड़्र् ढ़्र् 399 ऩ्र् 401 फ़्र् \
    405 य़्र् ऱ्र् 408 ऴ्र् 416 क्त ख्न ङ्म त्त त्न द्ग द्घ द्द द्ध द्न द्ब द्भ द्म द्य द्व प्त श्न \
    श्च श्ल श्व ष्ट ष्ठ ष्ट्र ष्ठ्र स्त्र ह्न ह्म ह्य ह्ण ह्ल ह्व 448 ख्न् न्न् त्त् त्न् द्म् प्त् \
    श्न् श्च् श्ल् श्व् स्त्र् ङ्क ङ्ख ङ्ग ङ्घ न्न ि ि ि ि ि ु ु ू ू ृ ृ ॄ 477 ॢ ॣ ॒ कॢ कॣ ङ्रु ङ्रू \
    ङ्रृ ङ्रॄ छ्रु छ्रू छ्रृ छ्रॄ ट्रु ट्रू ट्रृ ट्रॄ ठ्रु ठ्रू ठ्रृ ठ्रॄ ड्रु ड्रू ड्रृ ड्रॄ ढ्रु \
    ढ्रू ढ्रृ ढ्रॄ दृ पॢ पॣ रु रू हृ हॄ 529 ड़्रु ड़्रू ड़्रृ ड़्रॄ ढ़्रु ढ़्रू ढ़्रृ ढ़्रॄ ष्ट्रु ष्ट्रू \
    ष्ट्रृ 541 ष्ठ्रु ष्ठ्रू ष्ठ्रृ 545 ा ी ी ी ी ी ी ॉ ॊ ो ौ ः ॅ ॆ े ै ँ ं ॑ ॓ ॔ र्े र्ै र्ी र्ी \
    र्ी र्ी र्ी र्ी र्ो र्ौ र्ॆ र्ॊ ईँ ईं ेँ ें ैँ ैं ोँ ों ौँ ौं र्ँ र्ं र्ेँ र्ें र्ैँ र्ैं र्ीँ \
    र्ीँ र्ीँ र्ीँ र्ीँ र्ीँ र्ीं र्ीं र्ीं र्ीं र्ीं र्ीं र्ोँ र्ों र्ौँ र्ौं र्ॆँ र्ॆं र्ॊँ र्ॊं \
    ष्टँ ष्ठँ ङ् छ् ट् ठ् ड् ढ् द् ह् ङ़् छ़् ट़् ठ़् ड़् ढ़् द़् ह़् ङ्र् छ्र् ट्र् ठ्र् ड्र् ढ्र् \
    द्र् ह्र् 644 ड़्र् ढ़्र् 648 द्ग् द्घ् द्द् द्ध् द्न् द्ब् द्भ् द्म् द्य् द्व् ष्ट् ष्ठ् ष्ट्र् \
    ष्ठ्र् ह्न् ह्ण् ह्ल् ह्व् 669 ड्ग क्क 864 ट्ट 871 ि ि ि ि ि ि ि ि ि";

/// What Kalimati has where Mangal has other glyphs.
const KALIMATI: &str = "\
18 ० १ २ ३ ४ ५ ६ ७ ८ ९ 675 ट्ट ट्ठ ट्ड ट्ढ ठ्ठ ड्ड ड्ढ छ्य ट्य ठ्य ड्य ढ्य ङ्य ठ्ड ठ्ढ ढ्ढ ढ्ड ञ्च् ञ्ज् ञ्च ञ्ज";

/// Kokila, Utsaah and Aparajita.
const KOKILA: &str = "\
49 ँ ं ः अ आ इ ई उ ऊ ऋ 62 ए ऐ ऑ 66 ओ औ क ख ग घ ङ च छ ज झ ञ ट ठ ड ढ ण त थ द ध न ऩ प फ ब भ म य \
    र ऱ ल ळ ऴ व श ष स ह ़ ऽ ा ि ी ु ू ृ 116 े ै ॉ 120 ो ौ ् 128 क़ ख़ ग़ ज़ ड़ ढ़ फ़ य़ 140 । 142 \
    ० १ २ ३ ४ ५ ६ ७ ८ ९ 164 ें र्े र्ें ैं र्ै र्ैं र् र्ं 174 श्र 176 त्त क्ष ज्ञ क् ख् ग् घ् ङ् \
    च् छ् ज् झ् ञ् ट् ठ् ड् ढ् ण् त् थ् द् ध् न् ऩ् प् फ् ब् भ् म् य् र् ऱ् ल् ळ् ऴ् व् श् ष् स् \
    ह् 220 फ़् 224 क्ष् 229 ि 233 ीं र्ी 236 ी 241 ू ु 248 क्र 250 ग्र 253 त्र द्र प्र फ्र ब्र 261 \
    स्र ह्र 265 क्त 280 ट्ट ट्ठ 294 द्ध 299 द्य द्व 302 प्त 306 श्च 308 श्ल श्व ष्ट ष्ठ 315 ह्य 318 \
    स्त्र 321 रु रू 328 ध्र 332 ों र्ो र्ों ौं र्ौ र्ौं 367 ट्र ठ्र ड्र 722 शृ";

/// Fonts that draw Nepali digits also for the plain ones.
#[must_use]
pub fn nepali_digits(name: &str) -> bool {
    name.to_ascii_lowercase().contains("kalimati")
}

fn table(text: &str) -> HashMap<u32, &str> {
    let mut out = HashMap::new();
    let mut at = 0;
    for word in text.split_whitespace() {
        if let Ok(n) = word.parse() {
            at = n;
        } else {
            out.insert(at, word);
            at += 1;
        }
    }
    out
}

fn tables() -> &'static [HashMap<u32, &'static str>; 3] {
    static ALL: OnceLock<[HashMap<u32, &'static str>; 3]> = OnceLock::new();
    ALL.get_or_init(|| [table(MANGAL), table(KOKILA), table(KALIMATI)])
}

fn ours(c: char) -> bool {
    ('\u{900}'..='\u{97f}').contains(&c)
}

fn consonant(c: char) -> bool {
    ('\u{915}'..='\u{939}').contains(&c) || ('\u{958}'..='\u{95f}').contains(&c)
}

/// The one letter that a text is, when it is one.
fn single(text: &str) -> Option<char> {
    let mut all = text.chars();
    all.next().filter(|_| all.next().is_none())
}

/// Sets right what a file says its glyphs are. `says` is by glyph number, `count` is how many
/// glyphs the font has, `wide` tells a glyph's width in thousandths. True when all of them are known.
pub fn mend(says: &mut HashMap<u32, String>, count: usize, wide: impl Fn(u32) -> f64) -> bool {
    let told: Vec<(u32, &str)> = says.iter().filter(|(_, t)| t.chars().any(ours)).map(|(g, t)| (*g, t.as_str())).collect();
    if told.len() < 3 {
        return false;
    }
    // The order that agrees with most of what the file says about its plain letters.
    let agrees = |t: &HashMap<u32, &str>| {
        let known: Vec<bool> = told.iter().filter_map(|(g, says)| Some(t.get(g)?.chars().next() == says.chars().next())).collect();
        let good = known.iter().filter(|k| **k).count();
        (good, known.len())
    };
    let best = tables()[..2].iter().enumerate().map(|(n, t)| (agrees(t), n)).max_by_key(|((good, _), _)| *good);
    if let Some(((good, all), n)) = best
        && good >= 3
        && good * 2 >= all
        && all * 2 >= told.len()
    {
        let own = if n == 0 && count <= 700 { &tables()[2] } else { &tables()[n] };
        says.extend(tables()[n].iter().chain(own).map(|(g, t)| (*g, (*t).to_owned())));
        // The space of both.
        says.insert(3, " ".into());
        return true;
    }
    in_order(says, wide);
    false
}

/// Fonts of no known order. Where many glyphs in a row are as far from their number as the letters are in Unicode, the
/// ones between are too; and a glyph that calls itself a letter that stands elsewhere is known by its width.
fn in_order(says: &mut HashMap<u32, String>, wide: impl Fn(u32) -> f64) {
    let plain: Vec<(u32, u32)> = says.iter().filter_map(|(g, t)| Some((*g, u32::from(single(t).filter(|c| ours(*c))?)))).collect();
    let mut steps: HashMap<i64, Vec<u32>> = HashMap::new();
    for (g, c) in plain {
        steps.entry(i64::from(c) - i64::from(g)).or_default().push(g);
    }
    let mut known: HashMap<u32, char> = HashMap::new();
    for (step, held) in steps.iter().filter(|(_, held)| held.len() >= 6) {
        let (from, to) = held.iter().fold((u32::MAX, 0), |n, g| (n.0.min(*g), n.1.max(*g)));
        for g in from..=to {
            if let Some(c) = u32::try_from(i64::from(g) + step).ok().and_then(char::from_u32).filter(|c| ours(*c)) {
                known.insert(g, c);
            }
        }
    }
    if known.is_empty() {
        return;
    }
    let places: std::collections::HashSet<char> = known.values().copied().collect();
    let all: Vec<u32> = says.keys().copied().collect();
    for g in all {
        if let Some(c) = known.get(&g) {
            says.insert(g, c.to_string());
            continue;
        }
        let Some(text) = says.get(&g) else { continue };
        let w = wide(g);
        let elsewhere = single(text).is_some_and(|c| consonant(c) && places.contains(&c));
        let right = if elsewhere && w > 60.0 && w < 360.0 {
            "ि"
        } else if elsewhere && w <= 0.0 {
            "र्"
        } else if matches!(text.as_str(), "ि" | "र्") && w > 420.0 {
            // Joined letters that nothing tells apart.
            "\u{fffd}"
        } else {
            continue;
        };
        says.insert(g, right.to_owned());
    }
    for (g, c) in known {
        says.insert(g, c.to_string());
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn said(all: &[(u32, &str)]) -> HashMap<u32, String> {
        all.iter().map(|(g, t)| (*g, (*t).to_owned())).collect()
    }

    #[test]
    fn the_order_of_a_font_beats_what_its_file_says() {
        // As Word stores "सामाजिक सुरक्षा": the j and the i have each other's places.
        let mut says = said(&[(160, "स"), (545, "ा"), (152, "म"), (135, "ि"), (468, "ज"), (128, "क"), (469, "ु"), (154, "र"), (162, "क्ष")]);
        mend(&mut says, 723, |_| 600.0);
        assert_eq!((says[&135].as_str(), says[&468].as_str(), says[&162].as_str()), ("ज", "ि", "क्ष"));
        assert_eq!(says[&91], "र्");
        let mut says = said(&[(68, "ि"), (108, "क"), (95, "र"), (103, "स"), (107, "ा"), (170, "थ")]);
        mend(&mut says, 723, |_| 600.0);
        assert_eq!((says[&68].as_str(), says[&108].as_str(), says[&170].as_str()), ("क", "ि", "र्"));
    }

    #[test]
    fn a_font_of_another_order_is_read_by_its_plain_letters() {
        let mut says = said(&[(1399, "क"), (1400, "ख"), (1401, "ग"), (1404, "र्"), (1406, "ज"), (1409, "ट"), (1414, "त"), (1418, "न"), (1431, "ि"), (1434, "स"), (7407, "क"), (6981, "ख"), (7373, "ि")]);
        mend(&mut says, 723, |g| match g { 7407 => 260.0, 6981 => 0.0, _ => 600.0 });
        assert_eq!((says[&1404].as_str(), says[&1431].as_str()), ("च", "व"));
        assert_eq!((says[&7407].as_str(), says[&6981].as_str(), says[&7373].as_str()), ("ि", "र्", "\u{fffd}"));
    }

    #[test]
    fn other_scripts_stay_as_they_are() {
        let mut says = said(&[(68, "a"), (69, "b"), (70, "c"), (71, "ि")]);
        let before = says.clone();
        mend(&mut says, 723, |_| 500.0);
        assert_eq!(says, before);
    }
}
