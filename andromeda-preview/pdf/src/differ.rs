//! What two versions of a text have in common and where they differ, word by word: words are numbers here, the same word
//! the same number. A part that only stands somewhere else is told as moved.

use std::collections::HashMap;
use std::ops::Range;

/// A part of the older text and what the newer one has in its place.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Piece {
    pub kind: Kind,
    pub old: Range<usize>,
    pub new: Range<usize>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Same,
    /// Other words, or words on one side only.
    Changed,
    /// The same words in another place; an empty range where they are not.
    Moved,
}

/// A run of `length` words that is the same from `old` and from `new` on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Run {
    old: usize,
    new: usize,
    length: usize,
}

/// Runs of so many words that stand once on each side are where to begin; shorter ones where there are none.
const GRAMS: [usize; 4] = [8, 4, 2, 1];
/// So many words on both sides together are compared one by one.
const SMALL: usize = 4000;
/// So many differences are followed there.
const DEEP: usize = 1200;
/// So many words in a row are the same part somewhere else, and not only a turn of phrase.
const MOVED: usize = 6;

/// The parts of both texts in the order of the newer one. `starts` says of each word of a side how well a part begins
/// with it: where "a b" became "a b c b" the new words are "c b" or "b c", and only one of them is a sentence.
#[must_use]
pub fn differ(old: &[u32], new: &[u32], starts: [&[u8]; 2]) -> Vec<Piece> {
    let mut runs = Vec::new();
    same(old, new, 0..old.len(), 0..new.len(), 0, &mut runs);
    runs.sort_unstable_by_key(|r| r.new);
    // Runs that go on in each other are one.
    let mut joined: Vec<Run> = Vec::new();
    for run in runs {
        match joined.last_mut() {
            Some(last) if last.old + last.length == run.old && last.new + last.length == run.new => last.length += run.length,
            _ => joined.push(run),
        }
    }
    let mut runs = calm(joined, old.len(), new.len());
    settle(old, new, starts, &mut runs);
    moved(old, new, &runs)
}

fn same(old: &[u32], new: &[u32], mut a: Range<usize>, mut b: Range<usize>, grams: usize, out: &mut Vec<Run>) {
    let ahead = old[a.clone()].iter().zip(&new[b.clone()]).take_while(|(x, y)| x == y).count();
    if ahead > 0 {
        out.push(Run { old: a.start, new: b.start, length: ahead });
        a.start += ahead;
        b.start += ahead;
    }
    let behind = old[a.clone()].iter().rev().zip(new[b.clone()].iter().rev()).take_while(|(x, y)| x == y).count();
    if behind > 0 {
        a.end -= behind;
        b.end -= behind;
        out.push(Run { old: a.end, new: b.end, length: behind });
    }
    if a.is_empty() || b.is_empty() {
        return;
    }
    let mut tried = false;
    for (i, &size) in GRAMS.iter().enumerate().skip(grams) {
        // Long rows of words first: where a part moved, the shortest way from one to the other goes through words that only
        // chance has in common.
        if size < 4 && !tried && a.len() + b.len() <= SMALL {
            tried = true;
            if step_by_step(old, new, &a, &b, out) {
                return;
            }
        }
        let found = anchors(old, new, &a, &b, size);
        if found.is_empty() {
            continue;
        }
        let (mut x, mut y) = (a.start, b.start);
        for (p, q) in found {
            if p < x || q < y {
                continue; // inside the one before
            }
            // As far as it goes on each side.
            let back = old[x..p].iter().rev().zip(new[y..q].iter().rev()).take_while(|(m, n)| m == n).count();
            let on = old[p..a.end].iter().zip(&new[q..b.end]).take_while(|(m, n)| m == n).count();
            same(old, new, x..p - back, y..q - back, i, out);
            out.push(Run { old: p - back, new: q - back, length: back + on });
            (x, y) = (p + on, q + on);
        }
        same(old, new, x..a.end, y..b.end, i, out);
        return;
    }
}

/// Places of `size` words that each side has once, in an order both keep.
fn anchors(old: &[u32], new: &[u32], a: &Range<usize>, b: &Range<usize>, size: usize) -> Vec<(usize, usize)> {
    fn once<'a>(text: &'a [u32], range: &Range<usize>, size: usize) -> HashMap<&'a [u32], Option<usize>> {
        let mut out = HashMap::new();
        for (i, gram) in text[range.clone()].windows(size).enumerate() {
            out.entry(gram).and_modify(|at| *at = None).or_insert(Some(range.start + i));
        }
        out
    }
    let (left, right) = (once(old, a, size), once(new, b, size));
    let mut pairs: Vec<(usize, usize)> =
        right.iter().filter_map(|(gram, at)| Some((left.get(gram).copied().flatten()?, (*at)?))).collect();
    pairs.sort_unstable_by_key(|p| p.1);
    // The longest row of them that also rises in the older text.
    let mut ends: Vec<usize> = Vec::new();
    let mut before = vec![usize::MAX; pairs.len()];
    for i in 0..pairs.len() {
        let at = ends.partition_point(|&e| pairs[e].0 < pairs[i].0);
        if at > 0 {
            before[i] = ends[at - 1];
        }
        if at == ends.len() {
            ends.push(i);
        } else {
            ends[at] = i;
        }
    }
    let mut out = Vec::with_capacity(ends.len());
    let mut at = ends.last().copied().unwrap_or(usize::MAX);
    while at != usize::MAX {
        out.push(pairs[at]);
        at = before[at];
    }
    out.reverse();
    out
}

/// The shortest way from one to the other (Myers). False when they are too far apart for that.
fn step_by_step(old: &[u32], new: &[u32], a: &Range<usize>, b: &Range<usize>, out: &mut Vec<Run>) -> bool {
    let (left, right) = (&old[a.clone()], &new[b.clone()]);
    let (n, m) = (left.len(), right.len());
    let most = (n + m).min(DEEP);
    let middle = most + 1;
    let mut far = vec![0_usize; 2 * middle + 1];
    let mut rows: Vec<Vec<usize>> = Vec::new();
    let mut done = None;
    'all: for d in 0..=most {
        rows.push(far[middle - d..=middle + d].to_vec());
        for k in (0..=2 * d).step_by(2) {
            let at = middle + k - d;
            let down = k == 0 || (k != 2 * d && far[at - 1] < far[at + 1]);
            let mut x = if down { far[at + 1] } else { far[at - 1] + 1 };
            // y = x - (k - d)
            let Some(mut y) = (x + d).checked_sub(k) else { continue };
            while x < n && y < m && left[x] == right[y] {
                x += 1;
                y += 1;
            }
            far[at] = x;
            if x >= n && y >= m {
                done = Some(d);
                break 'all;
            }
        }
    }
    let Some(last) = done else { return false };
    let (mut x, mut y) = (n, m);
    for d in (0..=last).rev() {
        let row = &rows[d]; // as it was before step d, from diagonal -d to d
        let get = |k: isize| usize::try_from(k + d.cast_signed()).ok().and_then(|i| row.get(i)).copied().unwrap_or(0);
        let k = x.cast_signed() - y.cast_signed();
        let (px, py) = if d == 0 {
            (0, 0)
        } else {
            let down = k == -d.cast_signed() || (k != d.cast_signed() && get(k - 1) < get(k + 1));
            let was = if down { k + 1 } else { k - 1 };
            let px = get(was);
            (px, (px.cast_signed() - was).max(0).cast_unsigned())
        };
        let start = if d == 0 { 0 } else { x - (x - px).min(y - py) };
        let length = x - start;
        if length > 0 {
            out.push(Run { old: a.start + start, new: b.start + y - length, length });
        }
        (x, y) = (px, py);
    }
    true
}

/// Leaves out what is the same only by chance: a word or two between changes that are longer than it.
fn calm(mut runs: Vec<Run>, old: usize, new: usize) -> Vec<Run> {
    let gap = |i: usize, runs: &[Run]| {
        let (a, b) = if i == 0 { (0, 0) } else { (runs[i - 1].old + runs[i - 1].length, runs[i - 1].new + runs[i - 1].length) };
        let (x, y) = runs.get(i).map_or((old, new), |r| (r.old, r.new));
        (x - a).max(y - b)
    };
    let mut kept: Vec<Run> = Vec::with_capacity(runs.len());
    runs.reverse();
    // What is kept, then the one in question, then the rest.
    while let Some(run) = runs.pop() {
        let next = runs.last().map_or((old, new), |r| (r.old, r.new));
        let ahead = (next.0 - run.old - run.length).max(next.1 - run.new - run.length);
        kept.push(run);
        // One that goes makes the change before it longer, so the one before may go too.
        while let Some(last) = kept.last().copied()
            && last.length <= 4
            && last.length < gap(kept.len() - 1, &kept)
            && last.length < if last == run { ahead } else { (next.0 - last.old - last.length).max(next.1 - last.new - last.length) }
        {
            kept.pop();
        }
    }
    kept
}

/// Moves words that are only on one side along the text to where they begin best.
fn settle(old: &[u32], new: &[u32], starts: [&[u8]; 2], runs: &mut [Run]) {
    for i in 1..runs.len() {
        let (before, after) = (runs[i - 1], runs[i]);
        let (x, y) = (before.old + before.length, before.new + before.length);
        let (gone, come) = (after.old - x, after.new - y);
        let (text, starts, from, count) = match (gone, come) {
            (0, 1..) => (new, starts[1], y, come),
            (1.., 0) => (old, starts[0], x, gone),
            _ => continue,
        };
        // Back while the word before it is also its last one, and on while its first one is also the word after it.
        let back = (1..before.length).take_while(|k| text[from - k] == text[from + count - k]).count();
        let on = (0..after.length.saturating_sub(1)).take_while(|k| text[from + k] == text[from + count + k]).count();
        let rank = |at: usize| starts.get(at).copied().unwrap_or(0);
        let Some(best) = (from - back..=from + on).rev().max_by_key(|&at| rank(at)) else { continue };
        if best < from {
            let by = from - best;
            runs[i - 1].length -= by;
            runs[i] = Run { old: after.old - by, new: after.new - by, length: after.length + by };
        } else {
            let by = best - from;
            runs[i - 1].length += by;
            runs[i] = Run { old: after.old + by, new: after.new + by, length: after.length - by };
        }
    }
}

fn moved(old: &[u32], new: &[u32], runs: &[Run]) -> Vec<Piece> {
    let mut gaps: Vec<(Range<usize>, Range<usize>)> = Vec::new();
    let (mut x, mut y) = (0, 0);
    for run in runs.iter().chain([&Run { old: old.len(), new: new.len(), length: 0 }]) {
        gaps.push((x..run.old, y..run.new));
        (x, y) = (run.old + run.length, run.new + run.length);
    }
    // Rows of words that went from one gap to another.
    let mut places: HashMap<&[u32], usize> = HashMap::new();
    for (gone, _) in &gaps {
        for (i, gram) in old[gone.clone()].windows(MOVED).enumerate() {
            places.entry(gram).or_insert(gone.start + i);
        }
    }
    let gap_of = |at: usize| gaps.iter().position(|(gone, _)| gone.contains(&at));
    let mut went: Vec<Run> = Vec::new();
    for (_, come) in &gaps {
        let mut i = come.start;
        while i + MOVED <= come.end {
            let found = places.get(&new[i..i + MOVED]).copied().filter(|&p| went.iter().all(|w| p + MOVED <= w.old || p >= w.old + w.length));
            let Some((p, home)) = found.and_then(|p| Some((p, &gaps[gap_of(p)?].0))) else {
                i += 1;
                continue;
            };
            let free = went.iter().map(|w| w.old).filter(|&o| o > p).min().unwrap_or(usize::MAX).min(home.end);
            let length = old[p..free].iter().zip(&new[i..come.end]).take_while(|(m, n)| m == n).count();
            went.push(Run { old: p, new: i, length });
            i += length;
        }
    }
    let mut out = Vec::new();
    let mut add = |kind, old: Range<usize>, new: Range<usize>| {
        if !old.is_empty() || !new.is_empty() {
            out.push(Piece { kind, old, new });
        }
    };
    for (i, (gone, come)) in gaps.iter().enumerate() {
        // What is left of the gap once the parts that moved are out: each of them parts it.
        let mut cuts: Vec<Run> = went.iter().filter(|w| come.contains(&w.new)).copied().collect();
        cuts.sort_unstable_by_key(|w| w.new);
        let mut left: Vec<Run> = went.iter().filter(|w| gone.contains(&w.old)).copied().collect();
        left.sort_unstable_by_key(|w| w.old);
        let mut rest: Vec<Range<usize>> = Vec::new();
        let mut from = gone.start;
        for w in &left {
            rest.push(from..w.old);
            from = w.old + w.length;
        }
        rest.push(from..gone.end);
        let mut rest = rest.into_iter().filter(|r| !r.is_empty());
        let mut from = come.start;
        for w in &cuts {
            if from < w.new {
                add(Kind::Changed, rest.next().unwrap_or(gone.end..gone.end), from..w.new);
            }
            add(Kind::Moved, w.old..w.old + w.length, w.new..w.new + w.length);
            from = w.new + w.length;
        }
        if from < come.end {
            add(Kind::Changed, rest.next().unwrap_or(gone.end..gone.end), from..come.end);
        }
        for r in rest {
            add(Kind::Changed, r, come.end..come.end);
        }
        if let Some(run) = runs.get(i) {
            add(Kind::Same, run.old..run.old + run.length, run.new..run.new + run.length);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn told(old: &str, new: &str) -> Vec<String> {
        let mut known: HashMap<String, u32> = HashMap::new();
        let mut number = |text: &str| -> Vec<u32> {
            text.split_whitespace().map(|w| { let next = u32::try_from(known.len()).unwrap(); *known.entry(w.to_owned()).or_insert(next) }).collect()
        };
        let (a, b) = (number(old), number(new));
        let (left, right): (Vec<&str>, Vec<&str>) = (old.split_whitespace().collect(), new.split_whitespace().collect());
        let starts = |words: &[&str]| -> Vec<u8> { (0..words.len()).map(|i| u8::from(i == 0 || words[i - 1].ends_with('.'))).collect() };
        let pieces = differ(&a, &b, [&starts(&left), &starts(&right)]);
        // Every word of both sides is told once.
        let mut seen = (vec![0; a.len()], vec![0; b.len()]);
        for p in &pieces {
            p.old.clone().for_each(|i| seen.0[i] += 1);
            p.new.clone().for_each(|i| seen.1[i] += 1);
            if p.kind != Kind::Changed {
                assert_eq!(a[p.old.clone()], b[p.new.clone()]);
            }
        }
        assert!(seen.0.iter().chain(&seen.1).all(|n| *n == 1), "{pieces:?}");
        pieces.iter().filter(|p| p.kind != Kind::Same)
            .map(|p| format!("{}{} > {}", if p.kind == Kind::Moved { "moved " } else { "" }, left[p.old.clone()].join(" "), right[p.new.clone()].join(" "))).collect()
    }

    #[test]
    fn a_word_that_changed_is_told_with_what_it_was() {
        assert_eq!(told("the rent is 12,000 a month", "the rent is 21,000 a month"), ["12,000 > 21,000"]);
        assert_eq!(told("one two three", "one two three"), [""; 0]);
        assert_eq!(told("", "all of it"), [" > all of it"]);
        assert_eq!(told("a b c d e f", "a b x c d e"), [" > x", "f > "]);
        assert_eq!(told("It is cold. It is late.", "It is cold. It is wet. It is late."), [" > It is wet."]);
    }

    #[test]
    fn words_that_are_the_same_by_chance_do_not_part_a_change() {
        assert_eq!(told("we meet at nine in the big hall upstairs tomorrow", "we meet before noon on the old market square tomorrow"),
            ["at nine in the big hall upstairs > before noon on the old market square"]);
    }

    #[test]
    fn a_part_that_only_moved_is_told_as_that() {
        let (a, b, c) = ("one of the first things that we do here", "nobody may smoke in any of the rooms at night", "the keys go back to the office in the end");
        assert_eq!(told(&format!("{a} {b} {c}"), &format!("{b} {a} {c}")).len(), 1);
        assert!(told(&format!("{a} {b} {c}"), &format!("{b} {a} {c}"))[0].starts_with("moved "));
    }

    #[test]
    fn nothing_is_lost_or_told_twice() {
        let mut seed = 11_u64;
        let mut next = |most: u64| { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; seed % most };
        for _ in 0..2000 {
            let mut words = || (0..next(24)).map(|_| ["a", "b", "c", "d"][usize::try_from(next(4)).unwrap()]).collect::<Vec<_>>().join(" ");
            let (old, new) = (words(), words());
            let _ = told(&old, &new);
        }
    }

    #[test]
    fn long_texts_with_many_changes_come_out_whole() {
        let mut seed = 7_u64;
        let mut next = || { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; seed };
        let mut old: Vec<String> = (0..30_000).map(|_| format!("w{}", next() % 900)).collect();
        let before = old.join(" ");
        for _ in 0..200 {
            let at = usize::try_from(next() % 29_000).unwrap();
            old[at] = "NEW".into();
        }
        let part: Vec<String> = old.drain(5000..5400).collect();
        old.splice(20_000..20_000, part);
        let told = told(&before, &old.join(" "));
        assert!((190..230).contains(&told.len()), "{}", told.len());
        assert!(told.iter().any(|t| t.starts_with("moved ")));
    }
}
