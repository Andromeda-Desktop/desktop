//! Drawn shapes: letters can be drawn as shapes too, and a line under a word is as long as the word was.

use super::follow::{Plan, inverse, meet, on, round};
use super::line::Edge;
use crate::object::write_real;
use crate::placed::Matrix;

#[derive(Clone, Copy, Debug)]
enum Step {
    To(f64, f64),
    Line(f64, f64),
    Curve([f64; 6]),
}

/// One piece of a shape, from where the pen is set down to where it is set down again.
#[derive(Clone, Debug, Default)]
pub(super) struct Sub {
    steps: Vec<Step>,
    closed: bool,
}

pub(super) fn take(subs: &mut Vec<Sub>, op: &[u8], n: &[f64]) {
    let last = subs.last().map_or((0.0, 0.0), Sub::end);
    let mut add = |step: Step| {
        if subs.last().is_none_or(|s| s.closed) {
            subs.push(Sub { steps: vec![Step::To(last.0, last.1)], closed: false });
        }
        if let Some(sub) = subs.last_mut() {
            sub.steps.push(step);
        }
    };
    match (op, n) {
        (b"m", [x, y]) => subs.push(Sub { steps: vec![Step::To(*x, *y)], closed: false }),
        (b"l", [x, y]) => add(Step::Line(*x, *y)),
        (b"c", [a, b, c, d, e, f]) => add(Step::Curve([*a, *b, *c, *d, *e, *f])),
        (b"v", [c, d, e, f]) => add(Step::Curve([last.0, last.1, *c, *d, *e, *f])),
        (b"y", [a, b, e, f]) => add(Step::Curve([*a, *b, *e, *f, *e, *f])),
        (b"h", _) => {
            if let Some(sub) = subs.last_mut() {
                sub.closed = true;
            }
        }
        (b"re", [x, y, w, h]) => {
            let steps = vec![Step::To(*x, *y), Step::Line(x + w, *y), Step::Line(x + w, y + h), Step::Line(*x, y + h)];
            subs.push(Sub { steps, closed: true });
        }
        _ => {}
    }
}

impl Sub {
    fn end(&self) -> (f64, f64) {
        match if self.closed { self.steps.first() } else { self.steps.last() } {
            Some(Step::To(x, y) | Step::Line(x, y) | Step::Curve([.., x, y])) => (*x, *y),
            None => (0.0, 0.0),
        }
    }

    fn points(&self) -> impl Iterator<Item = (f64, f64)> {
        self.steps.iter().flat_map(|s| match *s {
            Step::To(x, y) | Step::Line(x, y) => vec![(x, y)],
            Step::Curve([a, b, c, d, e, f]) => vec![(a, b), (c, d), (e, f)],
        })
    }

    fn each(&mut self, mut f: impl FnMut((f64, f64)) -> (f64, f64)) {
        for step in &mut self.steps {
            match step {
                Step::To(x, y) | Step::Line(x, y) => (*x, *y) = f((*x, *y)),
                Step::Curve(p) => {
                    for i in [0, 2, 4] {
                        (p[i], p[i + 1]) = f((p[i], p[i + 1]));
                    }
                }
            }
        }
    }

    /// Only lines, each along `u` or across it.
    fn straight(&self, at: Matrix, u: (f64, f64)) -> bool {
        let points: Vec<(f64, f64)> = self.points().map(|p| on(at, p)).collect();
        !self.steps.iter().any(|s| matches!(s, Step::Curve(_)))
            && points.windows(2).all(|w| {
                let (x, y) = (w[1].0 - w[0].0, w[1].1 - w[0].1);
                let long = x.hypot(y);
                long < 1e-6 || (x * u.0 + y * u.1).abs() / long > 0.9995 || (x * u.0 + y * u.1).abs() / long < 0.03
            })
    }
}

/// The straight edges of what is drawn, on the page: the lines of a table are where its words end.
pub(super) fn edges(subs: &[Sub], at: Matrix, out: &mut Vec<Edge>) {
    const MOST: usize = 20_000;
    for sub in subs.iter().filter(|s| !s.steps.iter().any(|s| matches!(s, Step::Curve(_)))) {
        let points: Vec<(f64, f64)> = sub.points().map(|p| on(at, p)).collect();
        let back = sub.closed.then(|| [points[points.len() - 1], points[0]]);
        let all = points.windows(2).map(|w| [w[0], w[1]]).chain(back);
        out.extend(all.filter(|[a, b]| (a.0 - b.0).hypot(a.1 - b.1) > 4.0).take(MOST.saturating_sub(out.len())));
    }
}

/// `place` holds most of `area`.
pub(super) fn covers(place: [f64; 4], area: [f64; 4]) -> bool {
    part(place, area) > 0.6
}

/// How much of `area` lies in `place`: of its length when it is a line.
fn part(place: [f64; 4], area: [f64; 4]) -> f64 {
    let one = |i: usize| {
        let long = area[i + 2] - area[i];
        let least = 0.01;
        let (from, to) = (area[i] - least, area[i + 2] + least);
        ((place[i + 2].min(to) - place[i].max(from)) / (long + 2.0 * least)).clamp(0.0, 1.0)
    };
    one(0) * one(1)
}

/// Takes out what lies in the places to clear, and moves what belongs to a line that was set again. Whether that did
/// anything.
pub(super) fn rewrite(subs: &mut Vec<Sub>, at: Matrix, plan: &Plan) -> bool {
    let Some(back) = inverse(at) else { return false };
    let mut changed = false;
    subs.retain_mut(|sub| {
        let area = round(sub.points().map(|p| on(at, p)));
        if area[0] > area[2] || area[0].is_nan() {
            return true;
        }
        for shift in &plan.shifts {
            let slack = shift.high() * 0.25;
            let mut up = (f64::MAX, f64::MIN);
            let mut inside = true;
            for p in sub.points().map(|p| on(at, p)) {
                let b = p.0 * shift.up.0 + p.1 * shift.up.1;
                up = (up.0.min(b), up.1.max(b));
                // Its height is looked at as a whole: a colour behind a word is higher than the word.
                let level = (shift.band.0 + shift.band.1) / 2.0 - b;
                inside &= shift.inside((p.0 + shift.up.0 * level, p.1 + shift.up.1 * level), slack);
            }
            let middle = (up.0 + up.1) / 2.0;
            if inside && up.1 - up.0 < shift.high() * 1.6 && middle > shift.band.0 - slack && middle < shift.band.1 && sub.straight(at, shift.along) {
                sub.each(|p| on(back, shift.moved(on(at, p))));
                changed = true;
                return true;
            }
        }
        for place in plan.clear.iter().filter(|c| meet(**c, [area[0] - 0.01, area[1] - 0.01, area[2] + 0.01, area[3] + 0.01])) {
            if part(*place, area) > 0.4 {
                changed = true;
                return false;
            }
            // Of a shape that goes on outside, what lies in the place says nothing any more.
            sub.each(|p| {
                let (x, y) = on(at, p);
                if x <= place[0] || x >= place[2] || y <= place[1] || y >= place[3] {
                    return p;
                }
                changed = true;
                let near = |v: f64, low: f64, high: f64| if v - low < high - v { low } else { high };
                on(back, (near(x, place[0], place[2]), near(y, place[1], place[3])))
            });
        }
        true
    });
    changed
}

pub(super) fn write(subs: &[Sub], out: &mut Vec<u8>) {
    let mut put = |values: &[f64], op: &str| {
        for v in values {
            write_real(*v, out);
            out.push(b' ');
        }
        out.extend_from_slice(op.as_bytes());
        out.push(b'\n');
    };
    for sub in subs {
        for step in &sub.steps {
            match step {
                Step::To(x, y) => put(&[*x, *y], "m"),
                Step::Line(x, y) => put(&[*x, *y], "l"),
                Step::Curve(p) => put(p, "c"),
            }
        }
        if sub.closed {
            put(&[], "h");
        }
    }
}
