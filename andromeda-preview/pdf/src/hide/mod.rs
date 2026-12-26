//! Taking words, pictures and drawn shapes out of a file for good. A black box alone hides nothing: the words under it
//! can be copied, its length tells which word it was, and the file can say the same words in its bookmarks, its forms,
//! its tags for reading aloud or its older versions. Here the page is written again without them.

mod follow;
mod font;
mod line;
mod picture;
mod shape;
mod words;

pub use words::{telling, told};

use crate::doc::{Doc, Page, packed};
use crate::object::{Dict, Id, Obj, write_real};
use crate::placed::{Matrix, inherited};
use crate::qpdf::Decode;
use follow::{Fate, Follow, Glyph, Out, Plan, boxed, meet, on, round};
use line::{Line, Quad, Setting};
use std::collections::{BTreeMap, BTreeSet, HashSet};

/// A place to hide.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Area {
    pub page: usize,
    /// In points from the top left of the page as it shows: left, top, right, bottom.
    pub rect: [f64; 4],
    /// It is these words, not this part of the page: their box need not be as long as they were.
    pub words: bool,
}

/// What was done.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Done {
    pub boxes: usize,
    /// Of those, the ones whose length tells nothing.
    pub alike: usize,
    /// Pictures with a part made black, and those that had to go as a whole.
    pub pictures: usize,
    pub dropped: usize,
    /// Fonts that still have letters only the hidden words were written with.
    pub fonts: usize,
    /// The words that went, as they were read.
    pub words: Vec<String>,
}

/// Draws a file of one page at one pixel to a point: width, height, and red, green and blue bytes. For pictures stored
/// in ways only the page reader knows.
pub type Draw<'a> = dyn FnMut(&[u8], usize, usize) -> Option<(usize, usize, Vec<u8>)> + 'a;

/// One page while its changes are worked out.
struct Work {
    page: Page,
    /// All of it in one, or only what is not ours.
    data: Vec<u8>,
    over: Vec<Obj>,
    resources: Dict,
    out: Out,
    settings: Vec<Setting>,
    plan: Plan,
    /// Boxes as long as what they hide.
    fixed: Vec<Quad>,
    /// Where something is hidden, for the marks that lie over the page.
    places: Vec<[f64; 4]>,
}

const INK: &str = "0.067 g";

/// Hides these places, as one edit. The words in them are gone from the document, and with the next save from the file.
/// `None` when nothing was there to do. `known` is what the places say as another reader has it.
pub fn hide(doc: &mut Doc, areas: &[Area], known: &[String], draw: &mut Draw) -> Option<Done> {
    let pages = doc.pages();
    let mut by_page: BTreeMap<usize, Vec<Area>> = BTreeMap::new();
    for area in areas.iter().filter(|a| a.page < pages.len() && a.rect[2] > a.rect[0] && a.rect[3] > a.rect[1]) {
        by_page.entry(area.page).or_default().push(*area);
    }
    let mut done = Done { words: known.to_vec(), ..Done::default() };
    if by_page.is_empty() {
        return None;
    }
    // Words in fields and in notes on the page are written over there.
    let mut rewritten: HashSet<u32> = HashSet::new();
    let mut all: Vec<Work> = Vec::new();
    for (&i, areas) in &by_page {
        let told = words::in_marks(doc, pages[i], areas, &mut rewritten, &mut done.words);
        all.push(look(doc, pages[i], areas, &told, &mut done.words));
    }
    let wide = width(&all);
    let mut replaced: BTreeSet<Id> = BTreeSet::new();
    let gone = |w: &Work| w.out.glyphs.iter().zip(&w.plan.fates).filter(|(_, f)| **f == Fate::Gone).filter_map(|(g, _)| w.out.font_ids[g.font]).collect::<Vec<_>>();
    let lost: BTreeSet<Id> = all.iter().flat_map(gone).collect();
    for work in &mut all {
        let mut quads = std::mem::take(&mut work.fixed);
        done.boxes += quads.len();
        for setting in &work.settings {
            let (shift, boxes) = setting.set(&work.out.glyphs, wide, &mut work.plan.fates);
            work.plan.shifts.push(shift);
            done.boxes += boxes.len();
            done.alike += boxes.len();
            quads.extend(boxes);
        }
        let out = write(doc, work, &quads, draw);
        done.pictures += out.blackened;
        done.dropped += out.dropped;
        replaced.extend(out.replaced);
        words::marks(doc, work.page.id, &work.places, &work.plan.shifts, &rewritten);
        words::untold(doc, work.page.id, &out.tags);
    }
    done.words.sort_unstable();
    done.words.dedup();
    words::elsewhere(doc, &done.words);
    words::unlinked(doc, &replaced);
    done.fonts = font::trim(doc, &lost);
    doc.commit_whole(by_page.keys().filter_map(|i| u32::try_from(*i).ok()).collect());
    Some(done)
}

/// A letter's place from its line to half its height, a little within its sides: what must lie in a place to be hidden.
/// For words only its middle: the box of a line reaches into the ones above and below.
fn core(g: &Glyph, is_words: bool) -> [f64; 4] {
    let (from, to) = if g.down { (-0.35, 0.35) } else { (g.wide * 0.15, g.wide * 0.85) };
    let up = match (g.down, is_words) {
        (true, false) => (-0.7, -0.1),
        (true, true) => (-0.5, -0.3),
        (false, false) => (0.02, 0.5),
        (false, true) => (0.2, 0.36),
    };
    let (low, high) = (up.0 * g.tall, up.1 * g.tall);
    boxed(g.at, [from, low.min(high), to.max(from + 0.01), low.max(high)])
}

fn inside(place: [f64; 4], g: &Glyph, is_words: bool) -> bool {
    // Some fonts say they are flat, and so is the box of their words: on the line itself.
    let size = g.at[2].hypot(g.at[3]);
    let high = ((place[2] - place[0]) * g.at[2] / size).abs() + ((place[3] - place[1]) * g.at[3] / size).abs();
    let flat = !g.down && high < 0.4 * size * g.tall.abs();
    meet(place, core(g, is_words && !flat)) || (flat && meet(place, boxed(g.at, [0.15 * g.wide, -0.05 * g.tall.abs(), 0.85 * g.wide, 0.05 * g.tall.abs()])))
}

fn read(doc: &mut Doc, data: &[u8], resources: &Dict) -> Out {
    let mut none = |_: &mut Doc, _: &Obj, _: &Dict, _: Matrix, _: &[[f64; 4]]| None;
    let mut follow = Follow::new(doc, None, &mut none);
    follow.page(data, resources);
    follow.out
}

fn joined(doc: &Doc, parts: &[Obj]) -> Vec<u8> {
    let mut out = Vec::new();
    for id in parts.iter().filter_map(Obj::id) {
        out.extend(doc.data(id, Decode::General).unwrap_or_default());
        out.push(b'\n');
    }
    out
}

/// Whether each letter lies in a place.
fn hits(glyphs: &[Glyph], places: &[([f64; 4], bool)]) -> Vec<bool> {
    let mut out = Vec::with_capacity(glyphs.len());
    for g in glyphs {
        // A sign that takes no room goes with the letter it is drawn on.
        let with = g.wide.abs() < 0.02 && !g.down && out.last().copied().unwrap_or(false);
        out.push(with || places.iter().any(|(p, is_words)| inside(*p, g, *is_words)));
    }
    out
}

/// Finds what lies in the places of a page, and works out what is to happen to it.
fn look(doc: &mut Doc, page: Page, areas: &[Area], told: &[bool], words: &mut Vec<String>) -> Work {
    let places: Vec<([f64; 4], bool)> = areas.iter().map(|a| (page.rect_to_page(a.rect), a.words)).collect();
    let object = doc.get(page.id);
    let resources = inherited(doc, object.dict().unwrap_or(&Dict::new()), "Resources");
    let (own, mut over) = crate::stamp::own_parts(doc, page.id);
    let mut data = joined(doc, &own);
    let mut out = read(doc, &data, &resources);
    let mut hit = hits(&out.glyphs, &places);
    if !over.is_empty() {
        let ours = read(doc, &joined(doc, &over), &resources);
        if hits(&ours.glyphs, &places).contains(&true) {
            // Then page numbers and the like are a part of the page as any other.
            data = [b"q\n".to_vec(), data, b"\nQ\n".to_vec(), joined(doc, &std::mem::take(&mut over))].concat();
            out = read(doc, &data, &resources);
            hit = hits(&out.glyphs, &places);
        }
    }
    let blank = |i: usize| {
        let g = &out.glyphs[i];
        out.fonts[g.font].says(g.code).is_some_and(|t| !t.is_empty() && t.chars().all(char::is_whitespace))
    };
    // A picture drawn later covers the letter: what the reader sees there is the picture.
    let seen = |i: usize| {
        let g = &out.glyphs[i];
        let core = core(g, false);
        g.ink && !out.pictures.iter().any(|p| p.order > g.order && shape::covers(boxed(p.at, [0.0, 0.0, 1.0, 1.0]), core))
    };
    let one = |i: usize| out.fonts[out.glyphs[i].font].says(out.glyphs[i].code).and_then(|t| t.chars().next()).unwrap_or('?');
    // Dots up to a number tell where the words before them ended: they go with the words.
    let mut dots: Vec<usize> = Vec::new();
    let mut lines = Vec::new();
    for line in line::lines(&out.glyphs) {
        let Some(range) = line::leader(&line, &one).filter(|_| line.all.iter().any(|&i| hit[i])) else {
            lines.push(line);
            continue;
        };
        dots.extend(&line.all[range.clone()]);
        lines.extend(line::part(&line, 0..range.start, &out.glyphs));
        lines.extend(line::part(&line, range.end..line.all.len(), &out.glyphs));
    }
    let mut plan = Plan { fates: hit.iter().map(|h| if *h { Fate::Gone } else { Fate::Stay }).collect(), ..Plan::default() };
    for i in dots {
        plan.fates[i] = Fate::Gone;
    }
    // Letters without a size show nowhere, and could say what went.
    for (i, g) in out.glyphs.iter().enumerate() {
        if (g.at[0] * g.at[3] - g.at[1] * g.at[2]).abs() < 1e-4 {
            plan.fates[i] = Fate::Gone;
        }
    }
    let mut fixed = Vec::new();
    let mut marked = Vec::new();
    // The letters whose line is set again.
    let mut again: HashSet<usize> = HashSet::new();
    for (&(place, is_words), &told) in places.iter().zip(told) {
        let under: Vec<usize> = (0..hit.len()).filter(|&i| hit[i] && inside(place, &out.glyphs[i], is_words)).collect();
        if told && under.is_empty() {
            continue; // they stood in a field, and it says something else now
        }
        words.extend(words::said(doc, &out, &lines, &under));
        if is_words && under.iter().any(|&i| seen(i) && !blank(i)) {
            let (flat, other): (Vec<usize>, Vec<usize>) = under.iter().partition(|&&i| seen(i) && !out.glyphs[i].down);
            for &i in under.iter().filter(|&&i| seen(i)) {
                let g = &out.glyphs[i];
                plan.clear.push(boxed(g.at, [0.0, -0.2 * g.tall, g.wide, 0.78 * g.tall]));
            }
            let mut around: Option<[f64; 4]> = None;
            for &i in other.iter().filter(|&&i| seen(i)) {
                let one = boxed(out.glyphs[i].at, [-0.5, -0.9, 0.5, 0.1]);
                around = Some(around.map_or(one, |a| round([(a[0], a[1]), (a[2], a[3]), (one[0], one[1]), (one[2], one[3])].into_iter())));
            }
            fixed.extend(around.map(corners));
            again.extend(flat);
        } else {
            plan.clear.push(place);
            fixed.push(corners(place));
            for (i, _) in out.pictures.iter().enumerate().filter(|(_, p)| meet(boxed(p.at, [0.0, 0.0, 1.0, 1.0]), place)) {
                plan.black.entry(i).or_default().push(place);
            }
        }
        marked.push(place);
    }
    let boxes = words::fields(doc, page.id);
    let is_hit = |i: usize| hit[i];
    let around = line::Around { lines: &lines, boxes: &boxes, edges: &out.edges, sheet: page.area };
    let touched: Vec<usize> = lines.iter().enumerate().filter(|(_, l)| l.all.iter().any(|i| again.contains(i))).map(|(i, _)| i).collect();
    let quiet: Vec<&Line> = lines.iter().filter(|l| !l.all.iter().any(|i| hit[*i])).collect();
    let settings = touched
        .iter()
        .map(|&i| {
            let size = lines[i].size;
            let like: Vec<&Line> = quiet.iter().copied().filter(|l| (l.size - size).abs() < 0.05 * size).collect();
            let gap = line::usual_gap(if like.is_empty() { &quiet } else { &like }, &out.glyphs, &blank);
            line::plan(i, &around, &out.glyphs, &is_hit, &blank, gap)
        })
        .collect();
    Work { page, data, over, resources, out, settings, plan, fixed, places: marked }
}

fn corners(r: [f64; 4]) -> Quad {
    [(r[0], r[1]), (r[2], r[1]), (r[2], r[3]), (r[0], r[3])]
}

/// One width for every box of the document: the widest the lines have room for.
fn width(all: &[Work]) -> f64 {
    let mut sizes: Vec<f64> = all.iter().flat_map(|w| w.settings.iter().map(Setting::size)).collect();
    sizes.sort_by(f64::total_cmp);
    let Some(size) = sizes.get(sizes.len() / 2) else { return 0.0 };
    let fits = |wide: f64| all.iter().all(|w| w.settings.iter().all(|s| s.narrow(wide) > 0.92));
    [5.0, 4.2, 3.5, 2.8, 2.2].into_iter().map(|k| k * size).find(|w| fits(*w)).unwrap_or(1.8 * size)
}

/// Writes the page again, with its boxes on top.
fn write(doc: &mut Doc, work: &Work, quads: &[Quad], draw: &mut Draw) -> Out {
    let mut blacken = |doc: &mut Doc, object: &Obj, dict: &Dict, at: Matrix, places: &[[f64; 4]]| picture::blacken(doc, object, dict, at, places, draw);
    let mut follow = Follow::new(doc, Some(&work.plan), &mut blacken);
    let written = follow.page(&work.data, &work.resources);
    let out = follow.out;
    let mut data = b"q\n".to_vec();
    data.extend(if written.changed { &written.data } else { &work.data });
    data.extend_from_slice(b"\nQ\nq ");
    data.extend_from_slice(INK.as_bytes());
    data.push(b'\n');
    for quad in quads {
        draw_box(quad, &mut data);
    }
    data.extend_from_slice(b"Q\n");
    let old: Vec<Id> = crate::stamp::own_parts(doc, work.page.id).0.iter().filter_map(Obj::id).collect();
    let mut dict = crate::pages::on_its_own(doc, work.page.id);
    for key in ["Thumb", "PieceInfo", "Metadata", "LastModified"] {
        dict.remove(key);
    }
    let new = doc.add(packed(Dict::new(), data));
    if work.over.is_empty() {
        dict.set("Contents", Obj::Ref(new));
    } else {
        dict.set("Contents", crate::stamp::apart(doc, new, &work.over));
    }
    if written.changed {
        dict.set("Resources", written.resources);
    }
    doc.set(work.page.id, dict);
    let mut out = out;
    out.replaced.extend(old);
    out
}

/// A box with round corners.
fn draw_box(q: &Quad, out: &mut Vec<u8>) {
    let side = |a: (f64, f64), b: (f64, f64)| (b.0 - a.0).hypot(b.1 - a.1);
    let (w, h) = (side(q[0], q[1]), side(q[1], q[2]));
    if w <= 0.0 || h <= 0.0 {
        return;
    }
    let r = (h * 0.12).min(w / 2.0).min(3.0);
    let at = |x: f64, y: f64| {
        let m = [(q[1].0 - q[0].0) / w, (q[1].1 - q[0].1) / w, (q[3].0 - q[0].0) / h, (q[3].1 - q[0].1) / h, q[0].0, q[0].1];
        on(m, (x, y))
    };
    let mut put = |points: &[(f64, f64)], op: &str| {
        for &(x, y) in points {
            let (x, y) = at(x, y);
            write_real(x, out);
            out.push(b' ');
            write_real(y, out);
            out.push(b' ');
        }
        out.extend_from_slice(op.as_bytes());
        out.push(b'\n');
    };
    let k = r * 0.448;
    put(&[(r, 0.0)], "m");
    put(&[(w - r, 0.0)], "l");
    put(&[(w - k, 0.0), (w, k), (w, r)], "c");
    put(&[(w, h - r)], "l");
    put(&[(w, h - k), (w - k, h), (w - r, h)], "c");
    put(&[(r, h)], "l");
    put(&[(k, h), (0.0, h - k), (0.0, h - r)], "c");
    put(&[(0.0, r)], "l");
    put(&[(0.0, k), (k, 0.0), (r, 0.0)], "c");
    put(&[], "f");
}
