//! Finds where each written word begins in the sounds of its sentence. The two do not match one to one: `espeak-ng`
//! says "of the" as one word and "3.14" as four.

/// Which of the two a step of the alignment moves along.
const BOTH: u8 = 0;
const WORD_ONLY: u8 = 1;
const SENTENCE_ONLY: u8 = 2;

/// For each word of `words` (its own sounds), the index in `sentence` where it begins. The sounds of all words are
/// lined up with the sentence's by edit distance.
pub fn starts(sentence: &[char], words: &[Vec<char>]) -> Vec<usize> {
    let all: Vec<char> = words.concat();
    let width = sentence.len() + 1;
    // Where each cell of the distance table came from, to walk back along the best way.
    let mut came = vec![0_u8; (all.len() + 1) * width];
    let mut row: Vec<u32> = (0..width as u32).collect();
    came[..width].fill(SENTENCE_ONLY);
    for (i, &sound) in all.iter().enumerate() {
        let mut diagonal = row[0];
        row[0] += 1;
        came[(i + 1) * width] = WORD_ONLY;
        for j in 1..width {
            let both = diagonal + u32::from(sound != sentence[j - 1]);
            let (above, left) = (row[j] + 1, row[j - 1] + 1);
            diagonal = row[j];
            let (cost, from) = if both <= above && both <= left {
                (both, BOTH)
            } else if above <= left {
                (above, WORD_ONLY)
            } else {
                (left, SENTENCE_ONLY)
            };
            row[j] = cost;
            came[(i + 1) * width + j] = from;
        }
    }
    // The sentence index that each word sound stands at, or would be inserted at.
    let mut at = vec![0; all.len()];
    let (mut i, mut j) = (all.len(), sentence.len());
    while i > 0 {
        match came[i * width + j] {
            BOTH if j > 0 => {
                i -= 1;
                j -= 1;
                at[i] = j;
            }
            SENTENCE_ONLY if j > 0 => j -= 1,
            _ => {
                i -= 1;
                at[i] = j;
            }
        }
    }
    let mut first = 0;
    words
        .iter()
        .map(|word| {
            let start = at.get(first).copied().unwrap_or(sentence.len());
            first += word.len();
            start
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn chars(text: &str) -> Vec<char> {
        text.chars().collect()
    }

    fn found(sentence: &str, words: &[&str]) -> Vec<usize> {
        starts(&chars(sentence), &words.iter().map(|w| chars(w)).collect::<Vec<_>>())
    }

    #[test]
    fn words_that_run_together_or_are_said_differently_still_get_their_place() {
        // "of the" said as one, with the article reduced.
        assert_eq!(found("wʌnʌvðəbɛst", &["wʌn", "ʌv", "ðiː", "bɛst"]), [0, 3, 5, 7]);
        // A number that the sentence says longer than on its own.
        assert_eq!(found("paɪɪzθɹiːpɔɪntwʌnfoːɹ", &["paɪ", "ɪz", "θɹiːpɔɪntwʌnfɔːɹ"]), [0, 3, 5]);
        // A word without sounds takes the next one's place.
        assert_eq!(found("hælow", &["hæ", "", "low"]), [0, 2, 2]);
        assert_eq!(found("", &["a"]), [0]);
    }
}
