//! Splits the text to read into sentences, clauses and words. Every range is in bytes of the text given.

use std::ops::Range;

/// A sentence is cut here at the latest, so reading starts soon and a skip moves by a usable step.
const LONGEST: usize = 400;
/// Titles that end in a period without ending the sentence.
const TITLES: [&str; 12] = ["Mr", "Mrs", "Ms", "Dr", "Prof", "Sr", "Jr", "St", "Mt", "vs", "e.g", "i.e"];

/// The same in Nepali and Hindi, where a sentence ends with a danda.
const SHORT: [&str; 10] = ["डा", "प्रा", "रु", "नं", "सं", "पं", "मि", "श्री", "कि", "मो"];

fn closes(c: char) -> bool {
    matches!(c, '"' | '\'' | ')' | ']' | '}' | '”' | '’' | '»')
}

fn devanagari(c: char) -> bool {
    ('\u{900}'..='\u{97f}').contains(&c)
}

/// The language `text` is read in, for a reader of `user`: theirs when it is written with the same letters.
pub fn language(text: &str, user: &str) -> String {
    const SCRIPTS: [(&str, char, char); 18] = [
        ("ne", '\u{900}', '\u{97f}'),
        ("bn", '\u{980}', '\u{9ff}'),
        ("pa", '\u{a00}', '\u{a7f}'),
        ("gu", '\u{a80}', '\u{aff}'),
        ("or", '\u{b00}', '\u{b7f}'),
        ("ta", '\u{b80}', '\u{bff}'),
        ("te", '\u{c00}', '\u{c7f}'),
        ("kn", '\u{c80}', '\u{cff}'),
        ("ml", '\u{d00}', '\u{d7f}'),
        ("si", '\u{d80}', '\u{dff}'),
        ("th", '\u{e00}', '\u{e7f}'),
        ("my", '\u{1000}', '\u{109f}'),
        ("el", '\u{370}', '\u{3ff}'),
        ("ru", '\u{400}', '\u{52f}'),
        ("he", '\u{590}', '\u{5ff}'),
        ("ar", '\u{600}', '\u{6ff}'),
        ("ja", '\u{3040}', '\u{30ff}'),
        ("ko", '\u{ac00}', '\u{d7af}'),
    ];
    let count = |first, last| text.chars().filter(|c| (first..=last).contains(c)).count();
    let latin = text.chars().filter(|&c| c.is_alphabetic() && c < '\u{250}').count();
    let most = SCRIPTS.iter().map(|&(tag, first, last)| (count(first, last), tag)).max_by_key(|&(n, _)| n);
    let Some((_, tag)) = most.filter(|&(n, _)| n > latin) else {
        // Letters that are not the user's: most of what is written with them is English.
        let own = SCRIPTS.iter().any(|&(tag, ..)| tag == user)
            || matches!(user, "hi" | "mr" | "fa" | "ur" | "uk" | "bg" | "zh");
        return if own { "en".into() } else { user.into() };
    };
    match (tag, user) {
        ("ne", "hi" | "mr") | ("ar", "fa" | "ur") | ("ru", "uk" | "bg") => user.into(),
        // Nepali and Hindi are told apart by their smallest words, for a reader of neither.
        ("ne", user) if user != "ne" => {
            let has = |all: &[&str]| text.split_whitespace().filter(|w| all.contains(&w.trim_end_matches('।'))).count();
            let hindi = has(&["है", "हैं", "के", "का", "की", "में", "और", "से", "यह", "नहीं"]);
            if hindi > has(&["छ", "छन्", "र", "हो", "भएको", "गर्ने", "पनि", "यो", "थियो", "छैन"])
            {
                "hi"
            } else {
                "ne"
            }
            .into()
        }
        _ => tag.into(),
    }
}

/// The mark at byte `at` when it ends a sentence or clause there: followed by space or the end.
fn mark_at(text: &str, at: usize, c: char) -> Option<char> {
    let mark = match c {
        '.' | '…' => '.',
        '!' | '?' | ',' | ';' | ':' => c,
        '。' | '।' | '॥' | '۔' => return Some('.'),
        '！' => return Some('!'),
        '？' | '؟' => return Some('?'),
        '،' => return Some(','),
        _ => return None,
    };
    let after = text[at + c.len_utf8()..].trim_start_matches(closes);
    if !after.chars().next().is_none_or(char::is_whitespace) {
        return None;
    }
    if c == '.' {
        let before = &text[..at];
        let word = before.rsplit(|c: char| c.is_whitespace() || c == '(').next().unwrap_or_default();
        let initial = word.len() == 1 && word.chars().all(char::is_uppercase) && word != "I";
        let goes_on = after.trim_start().chars().next().is_some_and(char::is_lowercase);
        let short =
            TITLES.contains(&word) || SHORT.contains(&word) || (word.starts_with(devanagari) && word.contains('.'));
        if initial || goes_on || short {
            return None;
        }
    }
    Some(mark)
}

/// Where the piece that starts at `from` ends, and the mark that ends it.
fn end_of(text: &str, from: usize, stops: fn(char) -> bool) -> (usize, Option<char>) {
    let mut newline = None;
    for (at, c) in text[from..].char_indices().map(|(i, c)| (from + i, c)) {
        // A blank line ends a paragraph, whatever stands before it.
        if c == '\n' {
            if let Some(first) = newline {
                return (first, None);
            }
            newline = Some(at);
        } else if !c.is_whitespace() {
            newline = None;
        }
        if let Some(mark) = mark_at(text, at, c).filter(|&mark| stops(mark)) {
            let rest = &text[at + c.len_utf8()..];
            let closing = rest.len() - rest.trim_start_matches(closes).len();
            return (at + c.len_utf8() + closing, Some(mark));
        }
    }
    (text.len(), None)
}

/// `piece` without the space around it, as a range of `text`.
fn trimmed(text: &str, piece: Range<usize>) -> Range<usize> {
    let part = &text[piece.clone()];
    let start = piece.start + (part.len() - part.trim_start().len());
    start..start + part.trim().len()
}

/// Cuts a long sentence at its last clause, else its last space, else its last whole character before `LONGEST`.
fn bounded(text: &str, mut sentence: Range<usize>, into: &mut Vec<Range<usize>>) {
    while sentence.len() > LONGEST {
        let mut limit = sentence.start + LONGEST;
        while !text.is_char_boundary(limit) {
            limit -= 1;
        }
        let head = &text[sentence.start..limit];
        let cut = head
            .rmatch_indices([',', ';', ':'])
            .map(|(i, _)| i + 1)
            .find(|&i| head[i..].starts_with(char::is_whitespace))
            .or_else(|| head.rfind(char::is_whitespace))
            .filter(|&i| i > 0)
            .unwrap_or(head.len());
        let cut = sentence.start + cut;
        into.push(trimmed(text, sentence.start..cut));
        sentence = trimmed(text, cut..sentence.end);
    }
    if !sentence.is_empty() {
        into.push(sentence);
    }
}

/// The sentences in order. A sentence without a letter or digit says nothing and is left out.
pub fn sentences(text: &str) -> Vec<Range<usize>> {
    let mut out = Vec::new();
    let mut from = 0;
    while from < text.len() {
        let (end, _) = end_of(text, from, |mark| matches!(mark, '.' | '!' | '?'));
        let sentence = trimmed(text, from..end);
        if text[sentence.clone()].chars().any(char::is_alphanumeric) {
            bounded(text, sentence, &mut out);
        }
        // A paragraph end leaves the newline for the next piece to skip.
        from = if end == from { end + 1 } else { end };
    }
    out
}

/// The pieces between punctuation, each with the mark that the voice pauses or turns its pitch on.
pub fn clauses(sentence: &str) -> Vec<(Range<usize>, Option<char>)> {
    let mut out = Vec::new();
    let mut from = 0;
    while from < sentence.len() {
        let (end, mark) = end_of(sentence, from, |_| true);
        let clause = trimmed(sentence, from..end);
        if !clause.is_empty() {
            out.push((clause, mark));
        }
        from = if end == from { end + 1 } else { end };
    }
    out
}

/// The words that are marked while they are read: runs without space, without the punctuation around them.
pub fn words(sentence: &str) -> Vec<Range<usize>> {
    let punctuation = |c: char| closes(c) || ".,;:!?([{<>…“‘«—–-".contains(c) || "।॥۔؟،".contains(c);
    let base = sentence.as_ptr() as usize;
    sentence
        .split_whitespace()
        .filter_map(|run| {
            let word = run.trim_matches(punctuation);
            let at = word.as_ptr() as usize - base;
            (!word.is_empty()).then(|| at..at + word.len())
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn split(text: &str) -> Vec<&str> {
        sentences(text).into_iter().map(|r| &text[r]).collect()
    }

    #[test]
    fn a_period_inside_a_number_a_title_or_an_initial_does_not_end_a_sentence() {
        assert_eq!(
            split("Dr. Smith paid 3.50 to J. Doe, e.g. today. \"Why?\" I asked!"),
            ["Dr. Smith paid 3.50 to J. Doe, e.g. today.", "\"Why?\"", "I asked!"]
        );
        assert_eq!(split("So did I. Then we left."), ["So did I.", "Then we left."]);
    }

    #[test]
    fn a_danda_ends_a_sentence_and_a_period_after_a_short_form_does_not() {
        assert_eq!(
            split("डा. आशा राई वि.सं. २०८२ मा आइन्। रु. ५०० तिरे॥ ठीक छ. राम्रो"),
            ["डा. आशा राई वि.सं. २०८२ मा आइन्।", "रु. ५०० तिरे॥", "ठीक छ.", "राम्रो"]
        );
        let sentence = "यो ठूलो छ।";
        assert_eq!(words(sentence).into_iter().map(|r| &sentence[r]).collect::<Vec<_>>(), ["यो", "ठूलो", "छ"]);
    }

    #[test]
    fn the_language_is_told_by_the_letters_and_the_reader() {
        for (text, user, told) in [
            ("The library", "en", "en"),
            ("Die Bibliothek", "de", "de"),
            ("The library", "ne", "en"),
            ("यो पुस्तकालय ठूलो छ।", "en", "ne"),
            ("यह पुस्तकालय बड़ा है।", "en", "hi"),
            ("पुस्तकालय", "hi", "hi"),
            ("المكتبة", "fa", "fa"),
            ("12.5", "en", "en"),
        ] {
            assert_eq!(language(text, user), told, "{text} for {user}");
        }
    }

    #[test]
    fn a_blank_line_ends_a_sentence_and_a_wrapped_line_does_not() {
        assert_eq!(split("A title\n\nThe first line\nwraps here"), ["A title", "The first line\nwraps here"]);
        assert_eq!(split("  \n\n — \n"), Vec::<&str>::new());
    }

    #[test]
    fn offsets_count_utf8_bytes() {
        let text = "Grüße, Zoë! 日本語。 Fin";
        assert_eq!(sentences(text), [0..14, 15..27, 28..31]);
        let sentence = "«Zoë» said: “naïve” — 50%.";
        let found: Vec<_> = words(sentence).into_iter().map(|r| (r.start, &sentence[r])).collect();
        assert_eq!(found, [(2, "Zoë"), (9, "said"), (18, "naïve"), (32, "50%")]);
    }

    #[test]
    fn a_long_text_without_periods_is_cut_at_clauses_and_spaces() {
        let text = "word, ".repeat(200) + &"é".repeat(900);
        let parts = sentences(&text);
        assert!(parts.iter().all(|r| r.len() <= LONGEST && text.get(r.clone()).is_some()));
        assert!(text[parts[0].clone()].ends_with(','));
        let kept: usize = parts.iter().map(|r| text[r.clone()].chars().filter(|c| !c.is_whitespace()).count()).sum();
        assert_eq!(kept, text.chars().filter(|c| !c.is_whitespace()).count());
    }

    #[test]
    fn clauses_keep_their_mark_for_the_voice() {
        let sentence = "Well, yes; see: it works (mostly)!";
        let found: Vec<_> = clauses(sentence).into_iter().map(|(r, mark)| (&sentence[r], mark)).collect();
        assert_eq!(
            found,
            [("Well,", Some(',')), ("yes;", Some(';')), ("see:", Some(':')), ("it works (mostly)!", Some('!'))]
        );
    }
}
