//! 3-D charts (`c:bar3DChart`, `c:line3DChart`, `c:area3DChart`, `c:pie3DChart`): bars, cylinders,
//! cones, pyramids, ribbons and slabs standing on a floor with two walls, seen as `c:view3D` says,
//! and the data table under the columns.
//!
//! With right-angle axes the front stays a rectangle and depth runs up to the right; without them
//! the box is seen through a camera. The distances, the camera and the shades of the faces are
//! Word's, measured on charts of several sizes and turns.

use super::canvas::{Rect, fill, seg, stroke, text, text_w, widest, wrap};
use super::format::format_value;
use super::model::{Kind, Series};
use super::plot::{PERCENT, Scale, clip_polygon, extent, fill_poly, full_scale, has_values};
use super::polar::label_of;
use super::{AXIS, Chart, El, FRAC_PI_2, GRID, GraphicItem, LINE, PathSeg, Pos, Rgb, TAU, TextAlign};

/// What a bar looks like (`c:shape`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Solid {
    Box,
    Cylinder,
    /// Round and narrowing to a tip: over its own bar, or over the whole value axis (`to_max`).
    Cone {
        to_max: bool,
    },
    Pyramid {
        to_max: bool,
    },
}

/// How a 3-D chart is seen (`c:view3D`) and how deep its bars are.
#[derive(Clone, Copy, Debug)]
pub(super) struct View {
    rot_x: f32,
    rot_y: f32,
    /// Depth of a bar as a multiple of its width.
    depth: f32,
    /// Height of a pie's rim as a multiple of its own.
    height: f32,
    /// Gap between rows of bars as a multiple of their depth.
    gap: f32,
    /// The names of the series stand along the floor's right edge.
    names: bool,
    /// The camera's `c:perspective`; `None` for right-angle axes.
    perspective: Option<f32>,
    solid: Solid,
    /// Each series stands in a row of its own, one behind the other.
    rows: bool,
}

impl View {
    /// The view of the 3-D chart type `ty`; `None` for a flat one.
    pub(super) fn parse(chart: &El, plot: &El, ty: &El) -> Option<View> {
        if !ty.name.contains("3DChart") {
            return None;
        }
        let view = chart.child("c:view3D");
        let text = |el: Option<&El>, name: &str| el.and_then(|e| e.child(name)).and_then(|e| e.attr("val")).map(|v| v.trim().trim_end_matches('%').to_string());
        let num = |el: Option<&El>, name: &str, or: f32, lo: f32, hi: f32| {
            text(el, name).and_then(|v| v.parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(or).clamp(lo, hi)
        };
        let lying = text(Some(ty), "c:barDir").as_deref() == Some("bar");
        let right_angles = text(view, "c:rAngAx").is_none_or(|v| !matches!(v.as_str(), "0" | "false"));
        Some(View {
            rot_x: num(view, "c:rotX", 15.0, -90.0, 90.0),
            rot_y: num(view, "c:rotY", 20.0, 0.0, 360.0),
            depth: num(view, "c:depthPercent", 100.0, 20.0, 2000.0) / 100.0,
            height: num(view, "c:hPercent", 100.0, 5.0, 500.0) / 100.0,
            gap: num(Some(ty), "c:gapDepth", 150.0, 0.0, 500.0) / 100.0,
            names: plot.child("c:serAx").is_some_and(|a| text(Some(a), "c:delete").is_some_and(|v| matches!(v.as_str(), "0" | "false"))),
            perspective: (!right_angles && !lying).then(|| num(view, "c:perspective", 30.0, 1.0, 200.0)),
            solid: match text(Some(ty), "c:shape").as_deref() {
                Some("cylinder") => Solid::Cylinder,
                Some("cone") => Solid::Cone { to_max: false },
                Some("coneToMax") => Solid::Cone { to_max: true },
                Some("pyramid") => Solid::Pyramid { to_max: false },
                Some("pyramidToMax") => Solid::Pyramid { to_max: true },
                _ => Solid::Box,
            },
            rows: matches!(ty.name.as_str(), "c:line3DChart" | "c:area3DChart") || text(Some(ty), "c:grouping").as_deref() == Some("standard"),
        })
    }

    /// Where a point `z` deep lies from the one on the front it stands behind (right-angle axes).
    fn lean(self, z: f32) -> (f32, f32) {
        (z * self.rot_y.to_radians().sin(), -z * self.rot_x.to_radians().sin())
    }

    /// Depth of one row on the floor, its gap included, for bars `thick` wide.
    fn row(self, thick: f32) -> f32 {
        thick * self.depth * (1.0 + self.gap)
    }
}

/// The room Word leaves round a 3-D plot inside the flat one: left, right, top, bottom.
const INSET: (f32, f32, f32, f32) = (5.0, 6.35, 2.85, 1.77);

/// The camera of a chart without right-angle axes: it goes round the middle of the box by `rotY`,
/// then looks down by `rotX`, with a field of view of half `c:perspective` over the plot's height.
#[derive(Clone, Copy)]
struct Camera {
    centre: [f32; 3],
    /// (sin, cos) of `rotX` and of `rotY`.
    tilt: (f32, f32),
    turn: (f32, f32),
    focal: f32,
    dist: f32,
    off: (f32, f32),
    eye: (f32, f32),
}

impl Camera {
    /// The camera that shows the box behind `front`, `depth` deep, as large as `plot` holds it.
    fn fit(plot: Rect, front: Rect, depth: f32, view: View) -> Camera {
        let (mx, my) = ((INSET.0 + INSET.1) / 2.0, (INSET.2 + INSET.3) / 2.0);
        let eye = (plot.x + plot.w / 2.0, plot.y + plot.h / 2.0);
        let half = (view.perspective.unwrap_or(30.0) / 4.0).to_radians().tan().max(1e-3);
        let mut cam = Camera {
            centre: [front.x + front.w / 2.0, front.y + front.h / 2.0, depth / 2.0],
            tilt: view.rot_x.to_radians().sin_cos(),
            turn: view.rot_y.to_radians().sin_cos(),
            focal: plot.h / 2.0 / half,
            dist: 6.0 * front.h.max(front.w),
            off: (0.0, 0.0),
            eye,
        };
        let size = (front.w * front.w + front.h * front.h + depth * depth).sqrt();
        // The middle of what the camera shows of the box, and its size against the plot's.
        let seen = |cam: Camera| {
            let (mut x0, mut x1, mut y0, mut y1) = (f32::MAX, f32::MIN, f32::MAX, f32::MIN);
            for i in 0..8 {
                let pick = |bit: usize, lo: f32, len: f32| if i & bit != 0 { lo + len } else { lo };
                let (x, y) = cam.at(pick(1, front.x, front.w), pick(2, front.y, front.h), pick(4, 0.0, depth));
                (x0, x1, y0, y1) = (x0.min(x), x1.max(x), y0.min(y), y1.max(y));
            }
            let grow = ((x1 - x0) / (plot.w - 2.0 * mx).max(1.0)).max((y1 - y0) / (plot.h - 2.0 * my).max(1.0));
            ((x0 + x1) / 2.0, (y0 + y1) / 2.0, grow)
        };
        for _ in 0..50 {
            let (x, y, grow) = seen(cam);
            let k = cam.focal / cam.dist;
            cam.off.0 += (eye.0 - x) / k;
            cam.off.1 += (eye.1 - y) / k;
            // Never so close that the box reaches behind the eye.
            cam.dist = (cam.dist * grow).max(size);
        }
        // So close to the eye the steps above may not settle: the picture itself is fitted then.
        cam.focal /= seen(cam).2.max(1.0);
        let (x, y, _) = seen(cam);
        cam.eye = (cam.eye.0 + eye.0 - x, cam.eye.1 + eye.1 - y);
        cam
    }

    /// The point turned into the camera's own frame: across, down and away from the eye.
    fn turned(self, x: f32, y: f32, z: f32) -> (f32, f32, f32) {
        let (px, py, pz) = (x - self.centre[0], y - self.centre[1], z - self.centre[2]);
        let ((sy, cy), (sx, cx)) = (self.turn, self.tilt);
        let (vx, vz) = (px * cy + pz * sy, pz * cy - px * sy);
        (vx, py * cx - vz * sx, vz * cx + py * sx)
    }

    fn at(self, x: f32, y: f32, z: f32) -> (f32, f32) {
        let (vx, vy, vz) = self.turned(x, y, z);
        let k = self.focal / (self.dist + vz).max(1.0);
        (self.eye.0 + k * (vx + self.off.0), self.eye.1 + k * (vy + self.off.1))
    }
}

/// The chart's box: its front on the page before it is turned, its depth, and how it is seen.
#[derive(Clone, Copy)]
struct Space {
    view: View,
    front: Rect,
    depth: f32,
    camera: Option<Camera>,
}

impl Space {
    /// The box in `plot` with `names` points kept free on its right for the series' names.
    fn new(c: &Chart, view: View, plot: Rect, names: f32) -> Space {
        let rows = if view.rows { c.series.len().max(1) } else { 1 };
        let floor = |along: f32| view.row(slot(c, view, along).1) * rows as f32;
        if view.perspective.is_some() {
            // Fewer rows than categories: the box is wider against its height than the plot, by
            // 2n / (n + 2) for n categories.
            let n = c.n as f32;
            let widen = if rows > 1 && rows < c.n { 2.0 * n / (n + 2.0) } else { 1.0 };
            let front = Rect { w: plot.w * widen, ..plot };
            let depth = floor(front.w);
            return Space { view, front, depth, camera: Some(Camera::fit(plot, front, depth, view)) };
        }
        let (l, r, t, b) = INSET;
        let inner = Rect { x: plot.x + l, y: plot.y + t, w: (plot.w - l - r).max(1.0), h: (plot.h - t - b).max(1.0) };
        let depth = floor(if c.horizontal { inner.h } else { inner.w });
        let (dx, dy) = view.lean(depth);
        // Seen from below or from the left the back stands lower or further left than the front.
        let (left, under) = ((-dx).max(0.0), dy.max(0.0));
        let (dx, dy) = (dx.abs(), dy.abs());
        let w = (inner.w - names).max(1.0);
        let s = (inner.h / (inner.h + dy)).min(w / (inner.w + dx));
        let bottom = inner.bottom() - (inner.h - s * (inner.h + dy)) / 2.0 - s * under;
        let front = Rect { x: inner.x + (w - s * (inner.w + dx)) / 2.0 + s * left, y: bottom - s * inner.h, w: s * inner.w, h: s * inner.h };
        Space { view, front, depth: s * depth, camera: None }
    }

    /// Where a point of the box lies on the page.
    fn at(self, x: f32, y: f32, z: f32) -> (f32, f32) {
        match self.camera {
            Some(cam) => cam.at(x, y, z),
            None => {
                let (dx, dy) = self.view.lean(z);
                (x + dx, y + dy)
            }
        }
    }

    /// How far a point is from the one who looks: what is farther is drawn first.
    fn away(self, x: f32, y: f32, z: f32) -> f32 {
        self.camera.map_or(z, |cam| cam.turned(x, y, z).2)
    }
}

/// The room of one category `along` the category axis and the width of a bar in it.
fn slot(c: &Chart, view: View, along: f32) -> (f32, f32) {
    let group = along / c.n.max(1) as f32;
    let side = if c.kind == Kind::Bar && !c.stacked() && !view.rows { c.series.len().max(1) } else { 1 };
    (group, group / (side as f32 + c.gap))
}

/// `colour` times `k`.
fn shade(colour: Rgb, k: f32) -> Rgb {
    let ch = |v: u8| (f32::from(v) * k).round().clamp(0.0, 255.0) as u8;
    Rgb(ch(colour.0), ch(colour.1), ch(colour.2))
}

/// Text with its baseline at `y`: from `x`, centred on it or ending at it.
fn put(out: &mut Vec<GraphicItem>, x: f32, y: f32, s: &str, size: f32, align: TextAlign) {
    let (w, h) = (text_w(s, size) + 4.0, size * LINE);
    let x = match align {
        TextAlign::Left => x,
        TextAlign::Center => x - w / 2.0,
        TextAlign::Right => x - w,
    };
    text(out, Rect { x, y: y - 0.33 * size - h / 2.0, w, h }, s, size, align, false);
}

fn polyline(out: &mut Vec<GraphicItem>, pts: &[(f32, f32)], colour: Rgb, width: f32) {
    let segs = pts.iter().enumerate().map(|(i, p)| if i == 0 { PathSeg::Move(p.0, p.1) } else { PathSeg::Line(p.0, p.1) }).collect();
    stroke(out, segs, colour, width);
}

/// The lines of the walls and of the floor's far edge, and those of the data table.
const EDGE: Rgb = Rgb(0x86, 0x86, 0x86);
const LINE_WIDTH: f32 = 0.72;
/// How long the marks at the axes are.
const TICK: f32 = 4.0;
/// A legend key in the data table, points.
const KEY: f32 = 5.27;

/// A 3-D bar, column, line or area chart drawn on a chart `w` x `h` points whose title takes
/// `title` points at the top.
pub(super) fn cartesian(out: &mut Vec<GraphicItem>, c: &Chart, view: View, w: f32, h: f32, title: f32) {
    if c.n == 0 {
        return;
    }
    let fs = c.text_size;
    let (dlo, dhi) = extent(c);
    let vs = if c.percent() { PERCENT } else { full_scale(dlo, dhi, c.val.min, c.val.max) };
    let ticks: Vec<(f64, String)> = vs.ticks().into_iter().map(|t| (t, format_value(t, &c.val_fmt, vs.step))).collect();
    let tick_w = ticks.iter().map(|(_, s)| text_w(s, fs)).fold(0.0, f32::max);
    let names_w = c.series.iter().map(|s| text_w(&s.name, fs)).fold(0.0, f32::max);
    let table = if c.table && !c.horizontal { c.series.len() + 1 } else { 0 };
    let row_h = 1.51 * fs;
    let (val_labels, cat_labels) = (!c.val.deleted && c.val.labels, !c.cat.deleted && c.cat.labels);
    // The labels down the left and 15 points; the names of a data table stand 17 points in.
    let left = match (c.horizontal, val_labels, cat_labels) {
        (false, true, _) => tick_w + 15.0,
        (true, _, true) => widest(&c.cats, fs).min(w * 0.4) + 15.0,
        _ => 11.0,
    };
    let head = names_w + 13.5;
    let left = (if table > 0 { left.max(head + 17.0) } else { left }) + if c.legend == Some(Pos::Left) { names_w + 20.0 } else { 0.0 };
    let named = view.names && view.rows && c.series.len() > 1;
    let right = match c.legend {
        Some(Pos::Right) => names_w + 33.5,
        _ if view.perspective.is_some() => 11.0 + if named { names_w + 1.2 } else { 0.0 },
        _ if matches!(c.kind, Kind::Line | Kind::Area) => (w * 0.06).max(20.0),
        _ if c.horizontal => 11.0 + tick_w / 2.0,
        _ => 11.0,
    };
    let top = 10.7 + title + if c.legend == Some(Pos::Top) { fs * LINE + 6.0 } else { 0.0 };
    let below = c.legend == Some(Pos::Bottom);
    let wide = (w - left - right) / c.n as f32;
    let lines: Vec<Vec<String>> = if cat_labels { c.cats.iter().map(|s| if c.horizontal { vec![s.clone()] } else { wrap(s, wide * 0.9, fs) }).collect() } else { Vec::new() };
    let deep = if c.horizontal { 1 } else { lines.iter().map(Vec::len).max().unwrap_or(1) };
    let bottom = if table > 0 {
        table as f32 * row_h + if below { 28.6 } else { 8.0 }
    } else {
        (fs + 2.0) * deep as f32 + 12.0 + if below { 23.6 } else { 0.0 }
    };
    let plot = Rect { x: left, y: top, w: w - left - right, h: h - top - bottom };
    if !(plot.w >= 20.0 && plot.h >= 20.0) {
        return;
    }
    let space = Space::new(c, view, plot, if named { names_w + 12.0 } else { 0.0 });
    let f = space.front;
    let val = |v: f64| {
        let t = ((v - vs.lo) / (vs.hi - vs.lo)).clamp(0.0, 1.0) as f32;
        if c.horizontal { f.x + t * f.w } else { f.bottom() - t * f.h }
    };

    // Each gridline runs along the side wall to the back, then across the back.
    let grid = if c.val.grid_styled { GRID } else { Rgb::BLACK };
    let axis = |styled: bool| if styled { AXIS } else { Rgb::BLACK };
    if c.val.grid {
        for (t, _) in &ticks {
            let p = val(*t);
            let (a, b) = if c.horizontal { ((p, f.bottom()), (p, f.y)) } else { ((f.x, p), (f.right(), p)) };
            polyline(out, &[space.at(a.0, a.1, 0.0), space.at(a.0, a.1, space.depth), space.at(b.0, b.1, space.depth)], grid, LINE_WIDTH);
        }
    }
    let floor = [space.at(f.x, f.bottom(), 0.0), space.at(f.right(), f.bottom(), 0.0), space.at(f.right(), f.bottom(), space.depth)];
    let wall = [space.at(f.x, f.bottom(), 0.0), space.at(f.x, f.y, 0.0), space.at(f.x, f.y, space.depth)];
    // The edge away from the category axis' far end.
    let far = if c.horizontal { &wall } else { &floor };
    polyline(out, &far[1..], if c.val.grid_styled { GRID } else { EDGE }, LINE_WIDTH);
    for (pts, on, colour) in [
        (&floor, if c.horizontal { !c.val.deleted && c.val.line } else { !c.cat.deleted && c.cat.line }, axis(if c.horizontal { c.val.line_styled } else { c.cat.line_styled })),
        (&wall, if c.horizontal { !c.cat.deleted && c.cat.line } else { !c.val.deleted && c.val.line }, axis(if c.horizontal { c.cat.line_styled } else { c.val.line_styled })),
    ] {
        if on {
            polyline(out, &pts[..2], colour, LINE_WIDTH);
        }
    }
    if !c.val.deleted && c.val.line {
        let colour = axis(c.val.line_styled);
        for (t, _) in &ticks {
            let p = val(*t);
            let (x, y) = if c.horizontal { space.at(p, f.bottom(), 0.0) } else { space.at(f.x, p, 0.0) };
            stroke(out, if c.horizontal { seg(x, y, x, y + TICK) } else { seg(x - TICK, y, x, y) }, colour, LINE_WIDTH);
        }
    }
    if !c.cat.deleted && c.cat.line && table == 0 && c.n <= 200 {
        let colour = axis(c.cat.line_styled);
        for i in 0..=c.n {
            let t = i as f32 / c.n as f32;
            let (x, y) = if c.horizontal { space.at(f.x, f.bottom() - t * f.h, 0.0) } else { space.at(f.x + t * f.w, f.bottom(), 0.0) };
            stroke(out, if c.horizontal { seg(x - TICK, y, x, y) } else { seg(x, y, x, y + TICK) }, colour, LINE_WIDTH);
        }
    }

    let labels = match c.kind {
        Kind::Line | Kind::Area => ribbons(out, c, space, vs),
        _ => bars(out, c, space, vs),
    };

    if val_labels {
        for (t, s) in &ticks {
            let p = val(*t);
            if c.horizontal {
                let (x, y) = space.at(p, f.bottom(), 0.0);
                put(out, x, y + fs + 8.0, s, fs, TextAlign::Center);
            } else {
                let (x, y) = space.at(f.x, p, 0.0);
                put(out, x - 9.0, y + 0.3 * fs, s, fs, TextAlign::Right);
            }
        }
    }
    if cat_labels && table == 0 {
        let group = (if c.horizontal { f.h } else { f.w }) / c.n as f32;
        let widest_line = lines.iter().flatten().map(|s| text_w(s, fs)).fold(0.0, f32::max);
        let skip = if c.horizontal { 1 } else { ((widest_line / group.max(1.0)).ceil() as usize).max(1) };
        for (i, lines) in lines.iter().enumerate().filter(|(i, _)| i % skip == 0) {
            let mid = (i as f32 + 0.5) * group;
            for (k, s) in lines.iter().enumerate() {
                if c.horizontal {
                    let (x, y) = space.at(f.x, f.bottom() - mid, 0.0);
                    put(out, x - 9.0, y + 0.3 * fs, s, fs, TextAlign::Right);
                } else {
                    let (x, y) = space.at(f.x + mid, f.bottom(), 0.0);
                    let drop = if view.perspective.is_some() { 16.6 } else { fs + 8.0 };
                    put(out, x, y + drop + k as f32 * (fs + 2.0), s, fs, TextAlign::Center);
                }
            }
        }
    }
    for l in &labels {
        match l.place {
            Place::Above => put(out, l.x, l.y - 6.64, &l.text, fs, TextAlign::Center),
            Place::After => put(out, l.x + 6.45, l.y + 3.66, &l.text, fs, TextAlign::Left),
            Place::Middle => put(out, l.x, l.y + 3.66, &l.text, fs, TextAlign::Center),
        }
    }
    if named {
        let (gap, sink) = if view.perspective.is_some() { (8.25, 0.3 * fs) } else { (12.0, 3.9) };
        let rows = c.series.len() as f32;
        for (j, s) in c.series.iter().enumerate() {
            let (x, y) = space.at(f.right(), if c.horizontal { f.y } else { f.bottom() }, (j as f32 + 0.5) / rows * space.depth);
            put(out, x + gap, y + sink, &s.name, fs, TextAlign::Left);
        }
    }
    if table > 0 {
        data_table(out, c, f, head, row_h);
    }
}

/// A value to write once the bars stand, and where from its point.
struct Label {
    x: f32,
    y: f32,
    text: String,
    place: Place,
}

enum Place {
    Above,
    After,
    Middle,
}

/// One bar to draw: its place along the categories, its ends along the values and its front.
struct Bar {
    at: f32,
    from: f32,
    to: f32,
    z: f32,
    /// How wide it is at its two ends, of its full width (1 for boxes and cylinders).
    taper: (f32, f32),
    colour: Rgb,
}

/// The bars, the farthest first, and the labels of their values.
fn bars(out: &mut Vec<GraphicItem>, c: &Chart, space: Space, vs: Scale) -> Vec<Label> {
    let (f, view) = (space.front, space.view);
    let along = if c.horizontal { f.h } else { f.w };
    let (group, thick) = slot(c, view, along);
    let side = if c.stacked() || view.rows { 1 } else { c.series.len().max(1) };
    let deep = thick * view.depth;
    let val = |v: f64| ((v - vs.lo) / (vs.hi - vs.lo)).clamp(0.0, 1.0) as f32 * if c.horizontal { f.w } else { f.h };
    let mut up = vec![0.0f64; c.n];
    let mut down = vec![0.0f64; c.n];
    // How far each category's whole stack reaches, where its cones and pyramids have their tip.
    let reach: Vec<(f64, f64)> = (0..c.n)
        .map(|i| {
            let vals = || c.series.iter().filter_map(move |s| s.values.get(i).copied().flatten());
            (vals().filter(|v| *v > 0.0).sum(), vals().filter(|v| *v < 0.0).sum())
        })
        .collect();
    let mut list: Vec<Bar> = Vec::new();
    let mut labels = Vec::new();
    for (j, s) in c.series.iter().enumerate().filter(|(_, s)| has_values(s)) {
        for i in 0..c.n {
            let (Some(v), Some(up), Some(down)) = (s.values.get(i).copied().flatten(), up.get_mut(i), down.get_mut(i)) else { continue };
            let base = if !c.stacked() {
                0.0
            } else if v >= 0.0 {
                std::mem::replace(up, *up + v)
            } else {
                std::mem::replace(down, *down + v)
            };
            let (from, to) = (val(base), val(base + v));
            let at = i as f32 * group + (group - thick * side as f32) / 2.0 + if side > 1 { j as f32 * thick } else { 0.0 };
            let z = deep * view.gap / 2.0 + if view.rows { j as f32 * view.row(thick) } else { 0.0 };
            let tip = match view.solid {
                Solid::Box | Solid::Cylinder => None,
                Solid::Cone { to_max: true } | Solid::Pyramid { to_max: true } => Some(val(if v >= 0.0 { vs.hi } else { vs.lo })),
                _ if c.stacked() => reach.get(i).map(|r| val(if v >= 0.0 { r.0 } else { r.1 })),
                _ => Some(to),
            };
            let zero = val(0.0);
            let taper = tip.map_or((1.0, 1.0), |tip| {
                let span = tip - zero;
                let at = |p: f32| if span.abs() > 1e-3 { (1.0 - (p - zero) / span).clamp(0.0, 1.0) } else { 1.0 };
                (at(from), at(to))
            });
            if let Some(text) = label_of(s, i) {
                let mid = at + thick / 2.0;
                let (p, place) = if c.stacked() { ((from + to) / 2.0, Place::Middle) } else if c.horizontal { (from.max(to), Place::After) } else { (from.max(to), Place::Above) };
                let (x, y) = if c.horizontal { space.at(f.x + p, f.bottom() - mid, z) } else { space.at(f.x + mid, f.bottom() - p, z) };
                labels.push(Label { x, y, text, place });
            }
            let empty = c.point(j, i).map_or(s.no_fill, |p| p.no_fill || (s.no_fill && p.fill.is_none()));
            if !empty && (to - from).abs() > 1e-3 {
                let (from, to, taper) = if from <= to { (from, to, taper) } else { (to, from, (taper.1, taper.0)) };
                list.push(Bar { at, from, to, z, taper, colour: c.point_colour(j, i) });
            }
        }
    }
    let far = |b: &Bar| {
        let (a, p) = (b.at + thick / 2.0, (b.from + b.to) / 2.0);
        if c.horizontal { space.away(f.x + p, f.bottom() - a, b.z) } else { space.away(f.x + a, f.bottom() - p, b.z) }
    };
    // With right-angle axes the bars of a row cover each other from left to right.
    if space.camera.is_none() {
        list.sort_by(|a, b| a.at.total_cmp(&b.at));
    }
    list.sort_by(|a, b| far(b).total_cmp(&far(a)));
    for b in &list {
        // A point of the bar: across and deep as parts of its room, `p` from one end to the other.
        let at = |u: f32, v: f32, p: f32| {
            let k = b.taper.0 + (b.taper.1 - b.taper.0) * p;
            let (u, v) = (0.5 + (u - 0.5) * k, 0.5 + (v - 0.5) * k);
            let (a, l, z) = (b.at + u * thick, b.from + p * (b.to - b.from), b.z + v * deep);
            if c.horizontal { space.at(f.x + l, f.bottom() - a, z) } else { space.at(f.x + a, f.bottom() - l, z) }
        };
        match view.solid {
            Solid::Box | Solid::Pyramid { .. } => angular(out, b, c.horizontal, view.solid == Solid::Box, at),
            Solid::Cylinder | Solid::Cone { .. } => round(out, b, c.horizontal, at),
        }
    }
    labels
}

/// Twice the area of a polygon on the page, below zero when its corners run anticlockwise.
fn area(p: &[(f32, f32)]) -> f32 {
    (0..p.len()).filter_map(|i| Some((p.get(i)?, p.get((i + 1) % p.len())?))).map(|(a, b)| a.0 * b.1 - b.0 * a.1).sum()
}

/// The faces of a box or pyramid that are seen, each in Word's shade.
fn angular(out: &mut Vec<GraphicItem>, b: &Bar, lying: bool, square: bool, at: impl Fn(f32, f32, f32) -> (f32, f32)) {
    // A box is lit from above wherever it lies; a lying pyramid as a standing one on its side.
    let (front, side, end) = match (square, lying) {
        (true, false) => (1.0, 0.63, 0.76),
        (true, true) => (1.0, 0.76, 0.63),
        (false, _) => (1.06, 0.69, 0.76),
    };
    // Corners (across, deep, along) anticlockwise from outside, for a standing bar.
    let faces: [([(f32, f32, f32); 4], f32); 6] = [
        ([(1.0, 1.0, 0.0), (0.0, 1.0, 0.0), (0.0, 1.0, 1.0), (1.0, 1.0, 1.0)], front),
        ([(0.0, 1.0, 0.0), (0.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, 1.0, 1.0)], side),
        ([(0.0, 1.0, 0.0), (1.0, 1.0, 0.0), (1.0, 0.0, 0.0), (0.0, 0.0, 0.0)], end * 0.7),
        ([(1.0, 0.0, 0.0), (1.0, 1.0, 0.0), (1.0, 1.0, 1.0), (1.0, 0.0, 1.0)], side),
        ([(0.0, 0.0, 1.0), (1.0, 0.0, 1.0), (1.0, 1.0, 1.0), (0.0, 1.0, 1.0)], end),
        ([(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (1.0, 0.0, 1.0), (0.0, 0.0, 1.0)], front),
    ];
    for (corners, k) in faces {
        let pts = corners.map(|(u, v, p)| at(u, v, p));
        let seen = if lying { area(&pts) } else { -area(&pts) };
        if seen > 1e-3 {
            fill_poly(out, &pts, shade(b.colour, k));
        }
    }
}

/// A cylinder or cone: its outline in strips that go from dark to light and back, and its end.
fn round(out: &mut Vec<GraphicItem>, b: &Bar, lying: bool, at: impl Fn(f32, f32, f32) -> (f32, f32)) {
    const STEPS: usize = 48;
    let ring = |p: f32| -> Vec<(f32, f32)> {
        (0..STEPS)
            .map(|i| {
                let (s, c) = (i as f32 / STEPS as f32 * std::f32::consts::TAU).sin_cos();
                at(0.5 + 0.5 * c, 0.5 + 0.5 * s, p)
            })
            .collect()
    };
    let cap = ring(1.0);
    let body = hull(ring(0.0).into_iter().chain(cap.iter().copied()).collect());
    strips(out, &body, 24, lying, |t| shade(b.colour, if t < 0.45 { 0.72 + 0.35 * t / 0.45 } else { 1.07 - 0.27 * (t - 0.45) / 0.55 }));
    if b.taper.1 > 1e-3 {
        fill_poly(out, &cap, shade(b.colour, 0.76));
    }
}

/// `shape` filled in `n` strips across its width (down its height when `lying`), each in the
/// colour for its place from 0 to 1. Each strip runs on to the far side, so no seam shows.
fn strips(out: &mut Vec<GraphicItem>, shape: &[(f32, f32)], n: usize, lying: bool, colour: impl Fn(f32) -> Rgb) {
    let (x0, x1) = shape.iter().fold((f32::MAX, f32::MIN), |(a, b), p| (a.min(p.0), b.max(p.0)));
    let (y0, y1) = shape.iter().fold((f32::MAX, f32::MIN), |(a, b), p| (a.min(p.1), b.max(p.1)));
    if !(x1 > x0 && y1 > y0) {
        return;
    }
    strips_in(out, shape, Rect { x: x0, y: y0, w: x1 - x0, h: y1 - y0 }, n, lying, colour);
}

/// [`strips`] over `room`, which may be wider than the shape.
fn strips_in(out: &mut Vec<GraphicItem>, shape: &[(f32, f32)], room: Rect, n: usize, lying: bool, colour: impl Fn(f32) -> Rgb) {
    for i in 0..n {
        let (a, t) = (i as f32 / n as f32, (i as f32 + 0.5) / n as f32);
        // A lying one is a standing one on its side: dark below, light above.
        let rest = if lying { Rect { h: room.h * (1.0 - a), ..room } } else { Rect { x: room.x + room.w * a, w: room.w * (1.0 - a), ..room } };
        let part = clip_polygon(shape, rest);
        if part.len() >= 3 {
            fill_poly(out, &part, colour(t));
        }
    }
}

/// The smallest convex outline round `pts`.
fn hull(mut pts: Vec<(f32, f32)>) -> Vec<(f32, f32)> {
    pts.retain(|p| p.0.is_finite() && p.1.is_finite());
    pts.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.total_cmp(&b.1)));
    let cross = |o: (f32, f32), a: (f32, f32), b: (f32, f32)| (a.0 - o.0) * (b.1 - o.1) - (a.1 - o.1) * (b.0 - o.0);
    let half = |pts: &mut dyn Iterator<Item = (f32, f32)>| {
        let mut out: Vec<(f32, f32)> = Vec::new();
        for p in pts {
            while let [.., a, b] = out[..]
                && cross(a, b, p) <= 0.0
            {
                out.pop();
            }
            out.push(p);
        }
        out.pop();
        out
    };
    let mut out = half(&mut pts.iter().copied());
    out.extend(half(&mut pts.iter().rev().copied()));
    out
}

/// 3-D lines and areas, the last series at the back: a line is a ribbon one bar deep, an area a
/// slab under it.
fn ribbons(out: &mut Vec<GraphicItem>, c: &Chart, space: Space, vs: Scale) -> Vec<Label> {
    let (f, view) = (space.front, space.view);
    let (group, thick) = slot(c, view, f.w);
    let deep = thick * view.depth;
    let val = |v: f64| f.bottom() - ((v - vs.lo) / (vs.hi - vs.lo)).clamp(0.0, 1.0) as f32 * f.h;
    let zero = val(0.0);
    let mut labels = Vec::new();
    for (j, s) in c.series.iter().enumerate().rev().filter(|(_, s)| has_values(s)) {
        let z = j as f32 * view.row(thick) + deep * view.gap / 2.0;
        let pts: Vec<Option<(f32, f32)>> = (0..c.n)
            .map(|i| {
                let v = s.values.get(i).copied().flatten();
                let v = if c.kind == Kind::Area { Some(v.unwrap_or(0.0)) } else { v };
                v.map(|v| (f.x + (i as f32 + 0.5) * group, val(v)))
            })
            .collect();
        let colour = c.series_colour(j);
        let quad = |out: &mut Vec<GraphicItem>, a: (f32, f32), b: (f32, f32), k: f32| {
            let p = [space.at(a.0, a.1, z), space.at(b.0, b.1, z), space.at(b.0, b.1, z + deep), space.at(a.0, a.1, z + deep)];
            fill_poly(out, &p, shade(colour, k));
        };
        for pair in pts.windows(2) {
            if let [Some(a), Some(b)] = pair {
                quad(out, *a, *b, 0.82);
            }
        }
        if let (Kind::Area, Some(Some(first)), Some(Some(last))) = (c.kind, pts.first(), pts.last()) {
            quad(out, *last, (last.0, zero), 0.63);
            let outline = std::iter::once((first.0, zero)).chain(pts.iter().flatten().copied()).chain(std::iter::once((last.0, zero)));
            let front: Vec<(f32, f32)> = outline.map(|p| space.at(p.0, p.1, z)).collect();
            fill_poly(out, &front, colour);
        }
        for (i, p) in pts.iter().enumerate() {
            if let (Some(p), Some(text)) = (p, label_of(s, i)) {
                let (x, y) = space.at(p.0, p.1, z);
                labels.push(Label { x, y, text, place: Place::Above });
            }
        }
    }
    labels
}

/// The data table under a column chart (`c:dTable`): a row of categories, then one for each
/// series with its key, name and values.
fn data_table(out: &mut Vec<GraphicItem>, c: &Chart, f: Rect, head: f32, row_h: f32) {
    let fs = c.text_size;
    let rows = c.series.len() + 1;
    let (left, top) = (f.x - head, f.bottom());
    let bottom = top + rows as f32 * row_h;
    let col = f.w / c.n as f32;
    let mut lines = seg(left, top + row_h, left, bottom);
    for r in 1..=rows {
        lines.extend(seg(left, top + r as f32 * row_h, f.right(), top + r as f32 * row_h));
    }
    for i in 0..=c.n {
        lines.extend(seg(f.x + i as f32 * col, top, f.x + i as f32 * col, bottom));
    }
    stroke(out, lines, EDGE, LINE_WIDTH);
    let base = |r: usize| top + r as f32 * row_h + 1.15 * fs;
    let cell = |out: &mut Vec<GraphicItem>, i: usize, r: usize, s: &str| put(out, f.x + (i as f32 + 0.5) * col, base(r), s, fs, TextAlign::Center);
    for (i, s) in c.cats.iter().enumerate() {
        cell(out, i, 0, s);
    }
    for (j, s) in c.series.iter().enumerate() {
        let y = top + (j as f32 + 1.0) * row_h + (row_h - KEY) / 2.0;
        fill_poly(out, &[(left + 3.4, y), (left + 3.4 + KEY, y), (left + 3.4 + KEY, y + KEY), (left + 3.4, y + KEY)], c.series_colour(j));
        put(out, left + KEY + 5.7, base(j + 1), &s.name, fs, TextAlign::Left);
        for (i, text) in (0..c.n).filter_map(|i| Some((i, value_text(s, i)?))) {
            cell(out, i, j + 1, &text);
        }
    }
}

/// A value as the data table writes it.
fn value_text(s: &Series, i: usize) -> Option<String> {
    let v = s.values.get(i).copied().flatten()?;
    Some(format_value(v, s.fmt.as_deref().unwrap_or("General"), 1.0))
}

/// A 3-D pie: its top an ellipse `sin rotX` as high as it is wide on a rim that darkens from left
/// to right, its first slice starting at `rotY`.
pub(super) fn pie(out: &mut Vec<GraphicItem>, c: &Chart, view: View, w: f32, h: f32, title: f32) {
    let Some(s) = c.series.first() else { return };
    let vals: Vec<f64> = s.values.iter().map(|v| v.unwrap_or(0.0).max(0.0)).collect();
    let total: f64 = vals.iter().sum();
    if !(total > 0.0 && total.is_finite()) {
        return;
    }
    let (sin, cos) = view.rot_x.abs().max(5.0).to_radians().sin_cos();
    let rim = 0.261 * view.height * cos;
    let side = c.cats.iter().map(|s| text_w(s, c.text_size)).fold(0.0, f32::max).min(w * 0.4) + 33.5;
    let (top, bottom) = (24.05 + title, h - if c.legend == Some(Pos::Bottom) { 49.6 } else { 24.05 });
    let (left, right) = (if c.legend == Some(Pos::Left) { side } else { 11.0 }, w - if c.legend == Some(Pos::Right) { side } else { 11.0 });
    let a = ((right - left) / 2.0 - 0.05 * w).min((bottom - top) / (2.0 * sin + rim)) * 1.03;
    if !(a >= 2.0 && a.is_finite()) {
        return;
    }
    let (b, rim) = (a * sin, a * rim);
    let (cx, cy) = ((left + right) / 2.0, (top + bottom - rim) / 2.0);
    // A point `t` round from the top of the ellipse, `r` of the way out.
    let at = |t: f64, r: f32| (cx + r * a * t.sin() as f32, cy - r * b * t.cos() as f32);
    let steps = |sweep: f64| ((64.0 * sweep / TAU).ceil() as usize).clamp(2, 64);
    let mut t = f64::from(view.rot_y).to_radians();
    let slices: Vec<(usize, f64, f64)> = vals
        .iter()
        .enumerate()
        .filter(|(_, v)| **v > 0.0)
        .map(|(i, v)| {
            let from = t;
            t += v / total * TAU;
            (i, from, t)
        })
        .collect();
    let arc = |lo: f64, hi: f64| -> Vec<(f32, f32)> {
        let n = steps(hi - lo);
        (0..=n).map(|k| at(lo + (hi - lo) * k as f64 / n as f64, 1.0)).collect()
    };
    let room = Rect { x: cx - a, y: cy - b - 1.0, w: 2.0 * a, h: 2.0 * b + rim + 2.0 };
    for (i, t0, t1) in &slices {
        // The near half of the edge, from 3 o'clock round to 9, once for each turn.
        for turn in 0..3 {
            let (lo, hi) = (t0.max(FRAC_PI_2 + TAU * f64::from(turn)), t1.min(3.0 * FRAC_PI_2 + TAU * f64::from(turn)));
            if hi - lo < 1e-6 {
                continue;
            }
            let mut band = arc(lo, hi);
            band.extend(band.clone().into_iter().rev().map(|(x, y)| (x, y + rim)));
            for k in 0..40 {
                let t = (k as f32 + 0.5) / 40.0;
                let (x0, x1) = (room.x + room.w * k as f32 / 40.0, room.x + room.w * (k as f32 + 1.0) / 40.0);
                // A little over the next strip, so no seam shows.
                let part = clip_band(&band, x0, (x1 + 0.6).min(room.right()));
                if part.len() >= 3 {
                    fill_poly(out, &part, shade(c.point_colour(0, *i), (0.87 - 0.655 * t).max(0.40)));
                }
            }
        }
    }
    for (i, t0, t1) in &slices {
        let mut segs = vec![PathSeg::Move(cx, cy)];
        segs.extend(arc(*t0, *t1).into_iter().map(|(x, y)| PathSeg::Line(x, y)));
        segs.push(PathSeg::Close);
        fill(out, segs, c.point_colour(0, *i));
    }
    for (i, t0, t1) in &slices {
        if let Some(text) = label_of(s, *i) {
            let (x, y) = at((t0 + t1) / 2.0, 0.78);
            put(out, x, y + 3.66, &text, c.text_size, TextAlign::Center);
        }
    }
}

/// The part of a rim's `band` (its upper edge, then its lower one back) between `x0` and `x1`.
/// The band isn't convex, but each of its strips across is: the edges are cut one by one.
fn clip_band(band: &[(f32, f32)], x0: f32, x1: f32) -> Vec<(f32, f32)> {
    let (upper, lower) = band.split_at(band.len() / 2);
    let cut = |edge: &[(f32, f32)]| {
        let mut out: Vec<(f32, f32)> = Vec::new();
        for pair in edge.windows(2) {
            let [p, q] = pair else { continue };
            let (lo, hi) = (p.0.min(q.0).max(x0), p.0.max(q.0).min(x1));
            if hi < lo || (q.0 - p.0).abs() < 1e-6 {
                continue;
            }
            let y = |x: f32| p.1 + (q.1 - p.1) * (x - p.0) / (q.0 - p.0);
            let (a, b) = if p.0 <= q.0 { (lo, hi) } else { (hi, lo) };
            out.push((a, y(a)));
            out.push((b, y(b)));
        }
        out
    };
    let mut out = cut(upper);
    out.extend(cut(lower));
    out
}
