//! How the letters of a font are cut: how high, how dark, and whether they stand on feet. Two fonts are told apart by it
//! whatever they are called.

use std::collections::HashMap;

/// What is compared, the plain letters first.
pub(crate) const LETTERS: &str = "acemnorsuvwxzbdfhiklptgqyjIHTEFLNMSOADRPCBUV0123456789";
const LOW: &str = "acemnorsuvwxz";
/// Upright strokes that reach the line.
const LEGS: &str = "hiklmnrIHTFNMP";

/// The outline of a letter at size 1.
#[derive(Clone, Debug, Default)]
pub(crate) struct Shape {
    pub wide: f64,
    pub rounds: Vec<Vec<(f64, f64)>>,
}

impl Shape {
    /// Goes along a curve in a few straight steps.
    pub fn curve(round: &mut Vec<(f64, f64)>, a: (f64, f64), b: (f64, f64), to: (f64, f64)) {
        const STEPS: u8 = 6;
        let from = round.last().copied().unwrap_or(a);
        for i in 1..=STEPS {
            let t = f64::from(i) / f64::from(STEPS);
            let s = 1.0 - t;
            let at = |p: [f64; 4]| s * s * s * p[0] + 3.0 * s * s * t * p[1] + 3.0 * s * t * t * p[2] + t * t * t * p[3];
            round.push((at([from.0, a.0, b.0, to.0]), at([from.1, a.1, b.1, to.1])));
        }
    }

    fn sides(&self) -> impl Iterator<Item = ((f64, f64), (f64, f64))> + '_ {
        self.rounds.iter().flat_map(|r| r.iter().copied().zip(r.iter().copied().skip(1).chain(r.first().copied())))
    }

    /// From the lowest to the highest point.
    fn reach(&self) -> (f64, f64) {
        self.rounds.iter().flatten().fold((f64::INFINITY, f64::NEG_INFINITY), |(lo, hi), p| (lo.min(p.1), hi.max(p.1)))
    }

    fn area(&self) -> f64 {
        (self.sides().map(|(a, b)| a.0 * b.1 - b.0 * a.1).sum::<f64>() / 2.0).abs()
    }

    /// The same outline on its side.
    fn aside(&self) -> Self {
        Self { wide: self.wide, rounds: self.rounds.iter().map(|r| r.iter().map(|p| (p.1, p.0)).collect()).collect() }
    }

    /// How thick it is up and down in its middle: a hairline in some fonts, a stroke like all others in some.
    fn across(&self) -> f64 {
        let aside = self.aside();
        let (from, to) = aside.reach();
        aside.ink(f64::midpoint(from, to) + 1e-6)
    }

    /// How much of the line at `y` it covers.
    fn ink(&self, y: f64) -> f64 {
        let mut at: Vec<(f64, i32)> = self
            .sides()
            .filter(|(a, b)| (a.1 > y) != (b.1 > y))
            .map(|(a, b)| (a.0 + (y - a.1) / (b.1 - a.1) * (b.0 - a.0), if b.1 > a.1 { 1 } else { -1 }))
            .collect();
        at.sort_by(|a, b| a.0.total_cmp(&b.0));
        let (mut turns, mut covered) = (0, 0.0);
        for pair in at.windows(2) {
            turns += pair[0].1;
            covered += if turns == 0 { 0.0 } else { pair[1].0 - pair[0].0 };
        }
        covered
    }
}

pub(crate) type Shapes = HashMap<char, Shape>;

/// How one font has to be changed to stand beside another, and how far apart the two still are.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Match {
    /// How much larger it has to be set.
    pub fit: f64,
    /// The space it needs between its letters, where the other font sets them far apart by itself.
    pub apart: f64,
    /// 0 for the same look.
    pub off: f64,
}

/// How well `other` stands in for `own`, by the letters both have.
pub(crate) fn compare(own: &Shapes, other: &Shapes) -> Option<Match> {
    let mut both: Vec<(char, &Shape, &Shape)> = own.iter().filter_map(|(c, s)| Some((*c, s, other.get(c)?))).filter(|(_, a, b)| !a.rounds.is_empty() && !b.rounds.is_empty()).collect();
    if both.len() < 3 {
        return None;
    }
    both.sort_by_key(|b| b.0); // so that it always comes to the same
    let low = |c: char| LOW.contains(c);
    // Small letters are what a line looks as high as.
    let some = both.iter().filter(|b| low(b.0)).count() >= 2;
    let high = |s: &Shape| { let (lo, hi) = s.reach(); if some { hi } else { hi - lo } };
    let (a, b) = both.iter().filter(|b| !some || low(b.0)).fold((0.0, 0.0), |n, (_, a, b)| (n.0 + high(a), n.1 + high(b)));
    if a <= 0.0 || b <= 0.0 || !(0.4..2.5).contains(&(a / b)) {
        return None;
    }
    let fit = a / b;
    #[allow(clippy::cast_precision_loss)]
    let many = both.len() as f64;
    // The white between two letters.
    let white = |s: &Shape| { let (from, to) = s.aside().reach(); s.wide - (to - from) };
    let (own_white, white) = both.iter().fold((0.0, 0.0), |n, (_, a, b)| (n.0 + white(a) / many, n.1 + fit * white(b) / many));
    let apart = if own_white > 0.25 { (own_white - white).max(0.0) } else { 0.0 };
    let wide = both.iter().map(|(_, a, b)| (a.wide - apart - fit * b.wide).abs()).sum::<f64>() / many;
    let (a, b) = both.iter().fold((0.0, 0.0), |n, (_, a, b)| (n.0 + a.area(), n.1 + b.area() * fit * fit));
    if a <= 0.0 || b <= 0.0 {
        return None;
    }
    let (thin, other_thin) = both.iter().filter(|b| !"iljtfrI1".contains(b.0)).fold((0.0, 0.0), |n, (_, a, b)| (n.0 + a.across(), n.1 + b.across() * fit));
    let thin = if thin > 0.0 && other_thin > 0.0 { (thin / other_thin).ln().abs() / 0.25 } else { 0.0 };
    // A foot more or less shows at once.
    let feet = if matches!((feet(own), feet(other)), (Some(a), Some(b)) if a != b) { 4.0 } else { 0.0 };
    Some(Match { fit, apart, off: wide / 0.02 + (a / b).ln().abs() / 0.05 + thin + feet })
}

/// Its letters stand on feet; `None` when none of them can tell.
pub(crate) fn feet(shapes: &Shapes) -> Option<bool> {
    let (mut with, mut without) = (0, 0);
    for shape in LEGS.chars().filter_map(|c| shapes.get(&c)) {
        let (low, high) = shape.reach();
        if !(high - low).is_normal() || low.abs() > 0.03 {
            continue;
        }
        let (foot, leg) = (shape.ink(low + 0.012), shape.ink(low + 0.25 * (high - low)));
        if leg > 0.0 {
            if foot > 1.35 * leg { with += 1 } else { without += 1 }
        }
    }
    (with + without > 0).then_some(with > without)
}

/// Its strokes lean like those of an italic.
pub(crate) fn leans(shapes: &Shapes) -> bool {
    let middle = |s: &Shape, y: f64| {
        let all: Vec<f64> = s.sides().filter(|(a, b)| (a.1 > y) != (b.1 > y)).map(|(a, b)| a.0 + (y - a.1) / (b.1 - a.1) * (b.0 - a.0)).collect();
        #[allow(clippy::cast_precision_loss)]
        (!all.is_empty()).then(|| all.iter().sum::<f64>() / all.len() as f64)
    };
    let mut some = "lIHhikn".chars().filter_map(|c| shapes.get(&c)).filter_map(|s| {
        let (low, high) = s.reach();
        let at = |k: f64| middle(s, low + k * (high - low));
        Some((at(0.55)? - at(0.2)?) / (0.35 * (high - low)))
    });
    let (sum, n) = some.by_ref().fold((0.0, 0.0), |n, l| (n.0 + l, n.1 + 1.0));
    n > 1.0 && sum / n > 0.12
}

#[cfg(test)]
mod tests {
    use super::*;

    fn bar(x: f64, y: f64, wide: f64, high: f64) -> Vec<(f64, f64)> {
        vec![(x, y), (x + wide, y), (x + wide, y + high), (x, y + high)]
    }

    #[test]
    fn a_foot_shows() {
        let plain = Shape { wide: 0.3, rounds: vec![bar(0.1, 0.0, 0.1, 0.7)] };
        let foot = Shape { wide: 0.3, rounds: vec![bar(0.1, 0.0, 0.1, 0.7), bar(0.0, 0.0, 0.3, 0.03)] };
        assert_eq!(feet(&Shapes::from([('l', plain)])), Some(false));
        assert_eq!(feet(&Shapes::from([('l', foot)])), Some(true));
        assert_eq!(feet(&Shapes::new()), None);
    }

    #[test]
    fn small_letters_tell_the_size() {
        let of = |k: f64| "nmxo".chars().map(|c| (c, Shape { wide: 0.5 * k, rounds: vec![bar(0.1 * k, 0.0, 0.1 * k, 0.5 * k)] })).collect::<Shapes>();
        let found = compare(&of(0.8), &of(1.0)).unwrap();
        assert!((found.fit - 0.8).abs() < 1e-9 && found.off < 1e-6, "{found:?}");
    }
}
