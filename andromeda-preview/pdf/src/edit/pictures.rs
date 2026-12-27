//! The pictures of a page: which there are, and moving, sizing, replacing and taking them out.

use crate::doc::Doc;
use crate::edit::change::Refused;
use crate::edit::layout::{Block, Layout};
use crate::edit::trace::{Area, Trace, at, back, boxed, common, joined};
use crate::edit::write::{Changes, Laid, share, write};
use crate::marks::Picture;
use crate::placed::times;

/// A picture as a person sees it: a program may have cut it into strips.
#[derive(Clone, Debug)]
pub struct Shown {
    /// Its parts in [`Trace::drawn`].
    pub parts: Vec<usize>,
    /// What can be seen of it on the page.
    pub area: Area,
    /// It is what the page is drawn on, like a scan.
    pub ground: bool,
    /// Nothing under it shows through.
    pub solid: bool,
}

/// The pictures of a page, the topmost last.
#[must_use]
pub fn pictures(trace: &Trace) -> Vec<Shown> {
    let mut out: Vec<Shown> = Vec::new();
    for (i, d) in trace.drawn.iter().enumerate().filter(|(_, d)| d.picture) {
        let area = common(common(d.area, d.clip), trace.page.area);
        if area[2] - area[0] < 1.0 || area[3] - area[1] < 0.3 {
            continue;
        }
        // A strip lies against the one before it, as wide or as high.
        let near = |a: f64, b: f64| (a - b).abs() < 0.4;
        let strip = |o: &&mut Shown| {
            let a = o.area;
            let below = near(a[0], area[0]) && near(a[2], area[2]) && (near(a[1], area[3]) || near(a[3], area[1]));
            let beside = near(a[1], area[1]) && near(a[3], area[3]) && (near(a[0], area[2]) || near(a[2], area[0]));
            below || beside
        };
        match out.last_mut().filter(strip) {
            Some(o) => {
                o.parts.push(i);
                o.area = joined(o.area, area);
                o.solid &= d.solid;
            }
            None => out.push(Shown { parts: vec![i], area, ground: false, solid: d.solid }),
        }
    }
    for o in &mut out {
        o.ground = share(trace.page.area, o.area) > 0.85;
    }
    out
}

/// The picture lies over some of the words of a block and hides them.
#[must_use]
pub fn covers(layout: &Layout, shown: &Shown, block: &Block) -> bool {
    let t = &layout.trace;
    let after = shown.parts.iter().map(|&i| t.drawn[i].after).max().unwrap_or(0);
    let mut letters = block.lines.iter().flat_map(|l| &l.words).flat_map(|w| &w.letters).flat_map(|l| &l.glyphs);
    shown.solid && !shown.ground && share(block.area(), shown.area) > 0.01 && letters.all(|&g| t.glyphs[g].show < after)
}

/// Moves and sizes a picture: its box on the page becomes `to`.
///
/// # Errors
/// [`Refused`].
pub fn place(doc: &mut Doc, trace: &Trace, shown: &Shown, to: Area) -> Result<(), Refused> {
    let a = shown.area;
    let (w, h) = ((to[2] - to[0]) / (a[2] - a[0]), (to[3] - to[1]) / (a[3] - a[1]));
    if !(w.is_finite() && h.is_finite() && w > 1e-3 && h > 1e-3) {
        return Err(Refused::Unknown);
    }
    let m = [w, 0.0, 0.0, h, to[0] - a[0] * w, to[1] - a[1] * h];
    let laid = shown.parts.iter().filter_map(|&i| Some(Laid { index: i, to: times(trace.drawn.get(i)?.at, m), id: None })).collect();
    write(doc, trace, &Changes { laid, ..Changes::default() }).map_err(Refused::Failed)
}

/// Takes a picture off the page.
///
/// # Errors
/// [`Refused`].
pub fn remove(doc: &mut Doc, trace: &Trace, shown: &Shown) -> Result<(), Refused> {
    let gone = shown.parts.iter().map(|&i| (i, None)).collect();
    write(doc, trace, &Changes { pictures: gone, ..Changes::default() }).map_err(Refused::Failed)
}

/// Puts a picture on the page, upright for the reader and as large as fits in `into` without stretching it. The box it has
/// then.
///
/// # Errors
/// [`Refused`].
pub fn add(doc: &mut Doc, trace: &Trace, into: Area, picture: &Picture) -> Result<Area, Refused> {
    let (o, x) = (trace.page.to_page(0.0, 0.0), trace.page.to_page(1.0, 0.0));
    let long = (x.0 - o.0).hypot(x.1 - o.1);
    let (c, s) = ((x.0 - o.0) / long, (x.1 - o.1) / long);
    let own = [c, s, -s, c, 0.0, 0.0];
    let (Some(out), true) = (back(own), picture.width > 0 && picture.height > 0) else { return Err(Refused::Unknown) };
    let r = boxed(out, into);
    let (mut w, mut h) = (r[2] - r[0], r[3] - r[1]);
    if !(w > 1e-3 && h > 1e-3) {
        return Err(Refused::Unknown);
    }
    let shape = f64::from(picture.width) / f64::from(picture.height);
    if w / h > shape { w = h * shape } else { h = w / shape }
    let middle = [1.0, 0.0, 0.0, 1.0, f64::midpoint(into[0], into[2]), f64::midpoint(into[1], into[3])];
    let to = times([w, 0.0, 0.0, h, -w / 2.0, -h / 2.0], times(own, middle));
    let id = picture.add(doc);
    write(doc, trace, &Changes { added: vec![(id, to)], ..Changes::default() }).map_err(Refused::Failed)?;
    Ok(boxed(to, [0.0, 0.0, 1.0, 1.0]))
}

/// Puts another picture in the place of one, as large as fits there without stretching it. The box it has then.
///
/// # Errors
/// [`Refused`].
pub fn replace(doc: &mut Doc, trace: &Trace, shown: &Shown, picture: &Picture) -> Result<Area, Refused> {
    let (Some(&first), true) = (shown.parts.first(), picture.width > 0 && picture.height > 0) else { return Err(Refused::Unknown) };
    let d = &trace.drawn[first];
    // Upright for the reader, or along the lines of a picture that stands at an angle.
    let level = (d.at[0].abs() < 1e-3 * d.at[1].abs()) || (d.at[1].abs() < 1e-3 * d.at[0].abs());
    let turn = if level {
        let (o, x) = (trace.page.to_page(0.0, 0.0), trace.page.to_page(1.0, 0.0));
        (x.0 - o.0, x.1 - o.1)
    } else {
        (d.at[0], d.at[1])
    };
    let long = turn.0.hypot(turn.1);
    let (c, s) = (turn.0 / long, turn.1 / long);
    let own = [c, s, -s, c, 0.0, 0.0];
    let Some(out) = back(own) else { return Err(Refused::Unknown) };
    // Its room along its own sides.
    let (mut w, mut h) = if level {
        let r = boxed(out, shown.area);
        (r[2] - r[0], r[3] - r[1])
    } else {
        (d.at[0].hypot(d.at[1]), d.at[2].hypot(d.at[3]))
    };
    let shape = f64::from(picture.width) / f64::from(picture.height);
    if w / h > shape { w = h * shape } else { h = w / shape }
    let middle = if level {
        (f64::midpoint(shown.area[0], shown.area[2]), f64::midpoint(shown.area[1], shown.area[3]))
    } else {
        at(d.at, 0.5, 0.5)
    };
    let to = times([w, 0.0, 0.0, h, -w / 2.0, -h / 2.0], times(own, [1.0, 0.0, 0.0, 1.0, middle.0, middle.1]));
    let id = picture.add(doc);
    let gone = shown.parts[1..].iter().map(|&i| (i, None)).collect();
    write(doc, trace, &Changes { laid: vec![Laid { index: first, to, id: Some(id) }], pictures: gone, ..Changes::default() }).map_err(Refused::Failed)?;
    Ok(boxed(to, [0.0, 0.0, 1.0, 1.0]))
}
