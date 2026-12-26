//! What people hide before they send a file on: phone numbers, mail addresses, bank accounts, birth dates, the numbers
//! on their papers and names. Found by how they look and by the word before them, in English, Nepali and Hindi.

use std::ops::Range;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[repr(u32)]
pub enum Kind {
    Phone = 1,
    Mail = 2,
    /// Of a bank, or of a card.
    Account = 3,
    Birth = 4,
    /// Citizenship, passport, tax and licence numbers.
    Paper = 5,
    Name = 6,
    /// Words with capitals in a sentence: a name when the document says them more than once.
    Capitals = 7,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Find {
    pub kind: Kind,
    pub at: Range<usize>,
}

const PHONE: [&str; 14] =
    ["phone", "tel", "mobile", "cell", "call", "fax", "whatsapp", "viber", "contact", "फोन", "मोबाइल", "सम्पर्क", "संपर्क", "फ्याक्स"];
const ACCOUNT: [&str; 9] = ["account", "a/c", "acct", "acc no", "iban", "card", "खाता", "खाते", "कार्ड नं"];
const BIRTH: [&str; 8] = ["born", "birth", "dob", "d.o.b", "जन्म", "जन्‍म", "geboren", "né le"];
const PAPER: [&str; 17] = [
    "citizenship", "passport", "pan no", "pan number", "pan:", "vat no", "ssn", "social security", "national id", "nid", "licence", "license", "aadhaar",
    "नागरिकता", "राहदानी", "लाइसेन्स", "लेखा नम्बर",
];
const TITLES: [&str; 14] = ["mr", "mrs", "ms", "miss", "dr", "prof", "shri", "smt", "श्री", "श्रीमती", "सुश्री", "डा", "डॉ", "प्रा"];
const MONTHS: [&str; 44] = [
    "january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december", "jan", "feb", "mar", "apr",
    "jun", "jul", "aug", "sep", "sept", "oct", "nov", "dec", "वैशाख", "बैशाख", "जेठ", "असार", "साउन", "श्रावण", "भदौ", "असोज", "कात्तिक", "कार्तिक", "मंसिर",
    "मङ्सिर", "पुस", "पुष", "माघ", "फागुन", "फाल्गुन", "चैत", "चैत्र", "जनवरी",
];
/// The words of a form's own labels.
const LABELS: [&str; 15] =
    ["name", "number", "first", "last", "middle", "family", "given", "country", "address", "date", "title", "amount", "amt", "signature", "नाम"];
/// Words with a capital that are no part of a person's name.
const COMMON: [&str; 40] = [
    "the", "this", "that", "these", "and", "for", "with", "from", "dear", "section", "article", "chapter", "page", "table", "figure", "part", "act", "law",
    "court", "road", "street", "avenue", "university", "school", "college", "bank", "ministry", "department", "office", "government", "state", "states",
    "united", "national", "international", "company", "limited", "monday", "friday", "sunday",
];
/// How far before a number the word stands that says what it is.
const NEAR: usize = 48;

fn latin(c: char) -> char {
    match c {
        '०'..='९' => char::from_digit(u32::from(c) - u32::from('०'), 10).unwrap_or(c),
        '\u{2010}'..='\u{2015}' | '\u{2212}' => '-',
        '\u{a0}' | '\u{2007}' | '\u{202f}' | '\n' | '\t' => ' ',
        c => c,
    }
}

fn word(c: char) -> bool {
    c.is_alphanumeric() || ('\u{900}'..='\u{97f}').contains(&c) && !matches!(c, '।' | '॥')
}

/// Everything of these kinds in a page's text, in its order.
#[must_use]
pub fn finds(text: &[char]) -> Vec<Find> {
    let plain: Vec<char> = text.iter().map(|c| latin(*c)).collect();
    let mut out = mails(&plain);
    numbers(&plain, &mut out);
    names(text, &mut out);
    capitals(text, &mut out);
    out.sort_by_key(|f| (f.at.start, f.kind));
    out.dedup_by(|b, a| b.at.start < a.at.end);
    out
}

fn mails(text: &[char]) -> Vec<Find> {
    let mut out = Vec::new();
    for at in (0..text.len()).filter(|&i| text[i] == '@') {
        let before = |c: char| c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '%' | '+' | '-');
        let from = (0..at).rev().take_while(|&i| before(text[i])).last();
        let to = (at + 1..text.len()).take_while(|&i| text[i].is_ascii_alphanumeric() || matches!(text[i], '.' | '-')).last();
        let (Some(mut from), Some(mut to)) = (from, to) else { continue };
        while from < at && !text[from].is_ascii_alphanumeric() {
            from += 1;
        }
        while to > at && !text[to].is_ascii_alphanumeric() {
            to -= 1;
        }
        if from < at && text[at + 1..=to].contains(&'.') {
            out.push(Find { kind: Kind::Mail, at: from..to + 1 });
        }
    }
    out
}

/// The words before `at` that can say what stands there, in lower case: up to the end of the sentence before.
fn before(text: &[char], at: usize, least: usize) -> String {
    let from = at.saturating_sub(NEAR).max(least);
    let mut start = from;
    for i in from..at {
        let ends = matches!(text[i], '।' | '?' | '!') || (text[i] == '.' && i + 2 < at && text[i + 1] == ' ' && text[i + 2].is_uppercase());
        if ends {
            start = i + 1;
        }
    }
    text[start..at].iter().flat_map(|c| c.to_lowercase()).collect()
}

/// Whether one of these words stands there; a short one only as a word of its own.
fn has(said: &str, words: &[&str]) -> bool {
    words.iter().any(|w| {
        said.match_indices(w).any(|(at, _)| {
            let edge = |c: Option<char>| c.is_none_or(|c| !c.is_alphanumeric());
            edge(said[..at].chars().next_back()) && (w.chars().count() > 4 || !w.is_ascii() || edge(said[at + w.len()..].chars().next()))
        })
    })
}

/// A run of digits with single signs between them, and letters when it is a number of papers or a bank's.
fn run(text: &[char], from: usize) -> Range<usize> {
    let mut to = from;
    let mut last = from;
    while to < text.len() {
        let c = text[to];
        if c.is_ascii_digit() {
            last = to;
        } else if !matches!(c, ' ' | '-' | '.' | '(' | ')' | '/' | '+') || to - last > 2 || (c == ' ' && to > last + 1 && text[to - 1] == ' ') {
            break;
        }
        to += 1;
    }
    from..last + 1
}

fn digits(some: &[char]) -> Vec<u32> {
    some.iter().filter_map(|c| c.to_digit(10)).collect()
}

fn card(some: &[char]) -> bool {
    let d = digits(some);
    // In groups of four, or as 3782 822463 10005, or all in one.
    let groups: Vec<usize> = some.split(|c| !c.is_ascii_digit()).map(<[char]>::len).collect();
    let printed = groups.len() == 1 || groups == [4, 6, 5] || (groups.len() < 6 && groups[..groups.len() - 1].iter().all(|n| *n == 4) && groups[groups.len() - 1] <= 4);
    printed
        && (13..=19).contains(&d.len())
        && matches!(d[0], 2..=6)
        && d.iter().rev().enumerate().map(|(i, v)| if i % 2 == 1 { (v * 2) / 10 + (v * 2) % 10 } else { *v }).sum::<u32>() % 10 == 0
}

fn iban(some: &[char]) -> bool {
    let all: Vec<char> = some.iter().copied().filter(|c| *c != ' ').collect();
    (15..=34).contains(&all.len())
        && all[..2].iter().all(char::is_ascii_uppercase)
        && all[2..4].iter().all(char::is_ascii_digit)
        && all[4..].iter().chain(&all[..4]).filter_map(|c| c.to_digit(36)).fold(0, |rest, v| (rest * if v > 9 { 100 } else { 10 } + v) % 97) == 1
}

/// A date that starts there: 4/5/1990, 1990-05-04, 4 May 1990, May 4, 1990, २०४७ साल वैशाख ५.
fn date(text: &[char], from: usize) -> Option<Range<usize>> {
    #[derive(PartialEq)]
    enum Part {
        Number(usize, u32),
        Month,
        Sign,
        Other,
    }
    let mut parts: Vec<(Part, usize)> = Vec::new();
    let mut at = from;
    while at < text.len() && parts.len() < 9 {
        let start = at;
        if text[at].is_ascii_digit() {
            while at < text.len() && text[at].is_ascii_digit() {
                at += 1;
            }
            let value = text[start..at.min(start + 8)].iter().filter_map(|c| c.to_digit(10)).fold(0, |v, d| v * 10 + d);
            parts.push((Part::Number(at - start, value), at));
        } else if word(text[at]) {
            while at < text.len() && word(text[at]) {
                at += 1;
            }
            let said: String = text[start..at].iter().flat_map(|c| c.to_lowercase()).collect();
            let joins = ["th", "st", "nd", "rd", "of", "साल", "गते", "सन्"].contains(&said.as_str());
            parts.push((if MONTHS.contains(&said.as_str()) { Part::Month } else if joins { Part::Sign } else { Part::Other }, at));
        } else if matches!(text[at], ' ' | '/' | '-' | '.' | ',') {
            at += 1;
            parts.push((Part::Sign, at));
        } else {
            break;
        }
    }
    let year = |p: &Part| matches!(p, Part::Number(4, 1800..=2150));
    let day = |p: &Part| matches!(p, Part::Number(1 | 2, 1..=32));
    let short = |p: &Part| year(p) || matches!(p, Part::Number(2, _));
    let mut seen: Vec<(&Part, usize)> = Vec::new();
    for (part, end) in &parts {
        match part {
            Part::Sign => {}
            Part::Other => break,
            part => seen.push((part, *end)),
        }
        if let [(a, _), (b, _), (c, end)] = seen[..] {
            let right = (year(a) && (day(b) || *b == Part::Month) && day(c))
                || (day(a) && (day(b) || *b == Part::Month) && short(c))
                || (*a == Part::Month && day(b) && year(c));
            // More digits after it make it another kind of number.
            let goes_on = matches!(text.get(end), Some('-' | '/')) && text.get(end + 1).is_some_and(char::is_ascii_digit);
            return (right && !goes_on).then_some(from..end);
        }
    }
    None
}

fn numbers(text: &[char], out: &mut Vec<Find>) {
    let mut at = 0;
    // What was found before ends what the words before it speak of.
    let mut dated = 0;
    while at < text.len() {
        // Not the seconds of a time, or what follows the point of a number.
        let inner = at > 1 && matches!(text[at - 1], ':' | '.' | ',') && text[at - 2].is_ascii_digit();
        let starts = at == 0 || !(word(text[at - 1]) || inner);
        if starts
            && word(text[at])
            && let Some(when) = date(text, at)
        {
            if has(&before(text, at, dated), &BIRTH) {
                out.push(Find { kind: Kind::Birth, at: when.clone() });
            }
            dated = when.end;
            at = when.end;
            continue;
        }
        if starts && text[at].is_ascii_uppercase() && text.get(at + 1).is_some_and(char::is_ascii_uppercase) && text.get(at + 2).is_some_and(char::is_ascii_digit) {
            // Groups of four: the longest that adds up.
            let most = (at..text.len()).take(42).take_while(|&i| text[i].is_ascii_uppercase() || text[i].is_ascii_digit() || text[i] == ' ').last().map_or(at, |i| i + 1);
            if let Some(end) = (at + 15..=most).rev().find(|&end| text[end - 1] != ' ' && text.get(end).is_none_or(|c| !word(*c)) && iban(&text[at..end])) {
                out.push(Find { kind: Kind::Account, at: at..end });
                at = end;
                continue;
            }
        }
        let code = starts && text[at].is_ascii_alphanumeric();
        if code {
            // One word of letters and digits, or digits in groups.
            let end = (at..text.len()).take_while(|&i| text[i].is_ascii_alphanumeric() || (matches!(text[i], '-' | '/') && text.get(i + 1).is_some_and(char::is_ascii_alphanumeric))).last().map_or(at, |i| i + 1);
            let end = if text[at].is_ascii_digit() { end.max(run(text, at).end) } else { end };
            let count = digits(&text[at..end]).len();
            if count >= 5 {
                let said = before(text, at, 0);
                let (account, paper) = (last(&said, &ACCOUNT), last(&said, &PAPER));
                let plain = text[at..end].iter().all(|c| c.is_ascii_digit() || matches!(c, ' ' | '-'));
                let kind = if (plain && card(&text[at..end])) || (account.is_some() && account >= paper && account >= last(&said, &PHONE) && count <= 24) {
                    Some(Kind::Account)
                } else if (paper.is_some() && paper >= last(&said, &PHONE)) || social(&text[at..end]) {
                    Some(Kind::Paper)
                } else {
                    None
                };
                if let Some(kind) = kind {
                    out.push(Find { kind, at: at..end });
                    at = end;
                    continue;
                }
            }
        }
        let opens = text[at].is_ascii_digit() || (matches!(text[at], '+' | '(') && text.get(at + 1).is_some_and(|c| c.is_ascii_digit() || *c == '('));
        if starts && opens {
            let mut found = run(text, at);
            if text[at] == '(' && !text[found.clone()].contains(&')') {
                found.start += 1;
            }
            let ends = text.get(found.end).is_none_or(|c| !(word(*c) || *c == ',' && text.get(found.end + 1).is_some_and(char::is_ascii_digit)));
            if ends && phone(text, &found) {
                out.push(Find { kind: Kind::Phone, at: found.clone() });
            }
            at = found.end.max(at + 1);
            continue;
        }
        at += 1;
    }
}

/// Where the last of these words stands.
fn last(said: &str, words: &[&str]) -> Option<usize> {
    words.iter().filter(|w| has(said, &[**w])).filter_map(|w| said.rfind(w)).max()
}

fn social(some: &[char]) -> bool {
    let shape: String = some.iter().map(|c| if c.is_ascii_digit() { '0' } else { *c }).collect();
    shape == "000-00-0000"
}

fn phone(text: &[char], at: &Range<usize>) -> bool {
    let some = &text[at.clone()];
    let d = digits(some);
    if !(6..=15).contains(&d.len()) || some[1..].contains(&'+') || (some.iter().filter(|c| **c == '.').count() == 1 && !some.contains(&' ')) {
        return false;
    }
    let shape: String = some.iter().map(|c| if c.is_ascii_digit() { '0' } else { *c }).collect();
    let nepal = d.len() == 10 && d[0] == 9 && matches!(d[1], 6..=8);
    let line = d[0] == 0 && (8..=11).contains(&d.len()) && some.contains(&'-');
    let american = ["(000) 000-0000", "000-000-0000", "000.000.0000"].contains(&shape.as_str());
    let india = shape == "00000 00000" && matches!(d[0], 6..=9);
    (some[0] == '+' && d.len() >= 8) || nepal || line || american || india || has(&before(text, at.start, 0), &PHONE)
}

/// The names after "Mr" or "Name:": more would be a guess.
fn names(text: &[char], out: &mut Vec<Find>) {
    let words = |from: usize, most: usize| {
        // Words that can be a name, on this line.
        let mut end = None;
        let mut at = from;
        for _ in 0..most {
            let start = at;
            while at < text.len() && (word(text[at]) && !latin(text[at]).is_ascii_digit() || matches!(text[at], '\'' | '’' | '-' | '\u{200c}' | '\u{200d}')) {
                at += 1;
            }
            let said: String = text[start..at].iter().flat_map(|c| c.to_lowercase()).collect();
            if LABELS.contains(&said.as_str()) {
                break;
            }
            let first = text.get(start).copied().unwrap_or(' ');
            if at < start + 2 || !(first.is_uppercase() || ('\u{900}'..='\u{97f}').contains(&first)) {
                // The one letter of a middle name.
                if at == start + 1 && first.is_uppercase() && text.get(at) == Some(&'.') && text.get(at + 1) == Some(&' ') {
                    at += 2;
                    continue;
                }
                break;
            }
            end = Some(at);
            if text.get(at) != Some(&' ') {
                break;
            }
            at += 1;
        }
        end
    };
    let mut at = 0;
    while at < text.len() {
        if !word(text[at]) || (at > 0 && word(text[at - 1])) {
            at += 1;
            continue;
        }
        let end = (at..text.len()).take_while(|&i| word(text[i])).last().map_or(at, |i| i + 1);
        let said: String = text[at..end].iter().flat_map(|c| c.to_lowercase()).collect();
        let gap = |mut i: usize, signs: &[char]| {
            while text.get(i).is_some_and(|c| *c == ' ' || signs.contains(c)) {
                i += 1;
            }
            i
        };
        let found = if TITLES.contains(&said.as_str()) && (text[at].is_uppercase() || !text[at].is_ascii()) {
            let from = gap(end, &['.']);
            let most = if text.get(from).is_some_and(|c| c.is_ascii()) { 3 } else { 2 };
            (from > end).then(|| words(from, most).map(|to| from..to)).flatten()
        } else if matches!(said.as_str(), "name" | "नाम" | "थर") {
            let from = gap(end, &[':', '\u{903}', '-', '\n', '.']);
            text[end..from].iter().any(|c| matches!(c, ':' | '\u{903}' | '-')).then(|| words(from, 3).map(|to| from..to)).flatten()
        } else {
            None
        };
        if let Some(found) = found {
            at = found.end;
            out.push(Find { kind: Kind::Name, at: found });
        } else {
            at = end;
        }
    }
}

/// Two or three words with capitals, one after another, inside a sentence.
fn capitals(text: &[char], out: &mut Vec<Find>) {
    let mut at = 0;
    while at < text.len() {
        if !text[at].is_uppercase() || (at > 0 && word(text[at - 1])) {
            at += 1;
            continue;
        }
        let start = at;
        let mut count = 0;
        let mut end = at;
        while count < 3 && text.get(at).is_some_and(|c| c.is_uppercase()) {
            let to = (at..text.len()).take_while(|&i| text[i].is_alphabetic()).last().map_or(at, |i| i + 1);
            let said: String = text[at..to].iter().flat_map(|c| c.to_lowercase()).collect();
            let named = to > at + 1 && text[at + 1..to].iter().all(|c| c.is_lowercase()) && !COMMON.contains(&said.as_str()) && !MONTHS.contains(&said.as_str());
            if !named {
                at = to;
                count = if text.get(to) == Some(&' ') && text.get(to + 1).is_some_and(|c| c.is_uppercase()) { 0 } else { count };
                break;
            }
            count += 1;
            end = to;
            at = to;
            if text.get(to) != Some(&' ') {
                break;
            }
            at += 1;
        }
        let before = text[..start].iter().rev().find(|c| !matches!(c, ' ' | '\n'));
        if count > 1 && before.is_some_and(|c| c.is_lowercase() || matches!(c, ',' | '(' | ';')) {
            out.push(Find { kind: Kind::Capitals, at: start..end });
        }
        at = at.max(start + 1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn all(text: &str) -> Vec<(Kind, String)> {
        let text: Vec<char> = text.chars().collect();
        finds(&text).into_iter().map(|f| (f.kind, text[f.at].iter().collect())).collect()
    }

    fn one(text: &str) -> Option<(Kind, String)> {
        let mut all = all(text);
        assert!(all.len() < 2, "{all:?}");
        all.pop()
    }

    #[test]
    fn numbers_by_how_they_look() {
        for (text, kind, said) in [
            ("Ring 9841234567 today", Kind::Phone, "9841234567"),
            ("office +977-1-4412345, second floor", Kind::Phone, "+977-1-4412345"),
            ("(415) 555-2671", Kind::Phone, "(415) 555-2671"),
            ("फोन: ०१-४४१२३४५", Kind::Phone, "०१-४४१२३४५"),
            ("Tel. 44 12 34 5", Kind::Phone, "44 12 34 5"),
            ("card 4111 1111 1111 1111 was used", Kind::Account, "4111 1111 1111 1111"),
            ("to DE89 3704 0044 0532 0130 00 by May", Kind::Account, "DE89 3704 0044 0532 0130 00"),
            ("pays it to account 0123-456789-01 each month", Kind::Account, "0123-456789-01"),
            ("खाता नं. ०१२३४५६७८९०१", Kind::Account, "०१२३४५६७८९०१"),
            ("Citizenship No. 27-01-70-01234", Kind::Paper, "27-01-70-01234"),
            ("ना.प्र.नं. नागरिकता नम्बर १२३४५६", Kind::Paper, "१२३४५६"),
            ("Passport: PA1234567.", Kind::Paper, "PA1234567"),
            ("123-45-6789", Kind::Paper, "123-45-6789"),
            ("write to asha.rai@example.com.", Kind::Mail, "asha.rai@example.com"),
        ] {
            assert_eq!(one(text), Some((kind, said.to_owned())), "{text}");
        }
    }

    #[test]
    fn dates_only_of_a_birth() {
        for (text, said) in [
            ("The tenant was born on 4 May 1990 and works since 1 June 2010.", "4 May 1990"),
            ("Date of birth: 04/05/1990", "04/05/1990"),
            ("DOB 1990-05-04", "1990-05-04"),
            ("born May 4, 1990", "May 4, 1990"),
            ("जन्म मिति २०४७/०१/२१", "२०४७/०१/२१"),
            ("जन्म मिति २०४७ साल वैशाख ५", "२०४७ साल वैशाख ५"),
        ] {
            assert_eq!(one(text), Some((Kind::Birth, said.to_owned())), "{text}");
        }
    }

    #[test]
    fn other_numbers_stay() {
        for text in [
            "Signed on 12 March 2024 in Pokhara", "a rent of 25,000.00 a month", "Section 12.4.1 and 2010-2015", "Rs. 1234567.50", "pages 100 200 300",
            "ISBN 978-3-16-148410-0", "2083/01/15", "in 1990 2000 and 2010", "sent at 10:15:00 -0400 2012, call back", "He was born here. It cost 123456 in all.",
        ] {
            assert_eq!(one(text), None, "{text}");
        }
    }

    #[test]
    fn names_after_what_announces_them() {
        assert_eq!(one("between Mr. Mohan Thapa, the owner"), Some((Kind::Name, "Mohan Thapa".to_owned())));
        assert_eq!(one("Name: Asha K. Rai\nAddress"), Some((Kind::Name, "Asha K. Rai".to_owned())));
        assert_eq!(one("श्री मोहन थापा ले"), Some((Kind::Name, "मोहन थापा".to_owned())));
        assert_eq!(one("नाम: आशा राई"), Some((Kind::Name, "आशा राई".to_owned())));
        assert_eq!(one("The name of the house is old"), None);
        assert_eq!(one("Name:\nFamily Name\nCountry"), None);
        assert_eq!(one("the flat of Asha Rai from May"), Some((Kind::Capitals, "Asha Rai".to_owned())));
        assert_eq!(one("Lake View is a house. Green Hill too, by the Supreme Court"), None);
    }
}
