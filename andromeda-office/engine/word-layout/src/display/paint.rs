use super::{Rect, Rgb};

/// How an area is painted: one colour or a gradient (page points), opacities 0..1.
#[derive(Clone, Debug, PartialEq)]
pub enum Paint {
    Solid(Rgb, f32),
    /// A linear gradient from `p0` to `p1`; stops are (offset 0..1, colour, opacity).
    Linear {
        p0: (f32, f32),
        p1: (f32, f32),
        stops: Vec<(f32, Rgb, f32)>,
    },
    /// A circular gradient out from `c` to radius `r`; stops as [`Paint::Linear`]'s.
    Radial {
        c: (f32, f32),
        r: f32,
        stops: Vec<(f32, Rgb, f32)>,
    },
    /// Out from the sides of the rectangle `from` to those of `to` around it, the further way
    /// across or down deciding; stops as [`Paint::Linear`]'s.
    Box {
        from: Rect,
        to: Rect,
        stops: Vec<(f32, Rgb, f32)>,
    },
}

impl Paint {
    /// Opaque `c`.
    pub fn solid(c: Rgb) -> Paint {
        Paint::Solid(c, 1.0)
    }
    /// This paint with every opacity times `a` (soft edges' bands).
    pub fn faded(&self, a: f32) -> Paint {
        let fade = |s: &Vec<(f32, Rgb, f32)>| s.iter().map(|(o, c, x)| (*o, *c, x * a)).collect();
        match self {
            Paint::Solid(c, x) => Paint::Solid(*c, x * a),
            Paint::Linear { p0, p1, stops } => Paint::Linear { p0: *p0, p1: *p1, stops: fade(stops) },
            Paint::Radial { c, r, stops } => Paint::Radial { c: *c, r: *r, stops: fade(stops) },
            Paint::Box { from, to, stops } => Paint::Box { from: *from, to: *to, stops: fade(stops) },
        }
    }
    /// Inset soft-edge paints. Solid bands composite to the fill's target opacity.
    pub fn soft_bands(&self, radius: f32) -> Vec<(f32, Paint)> {
        match self {
            Paint::Solid(color, alpha) => {
                let alpha = if alpha.is_finite() { alpha.clamp(0.0, 1.0) } else { 1.0 };
                wordcraft_doc::effects::bands(-radius, 0.0, alpha).into_iter().map(|(grow, band)| (grow, Paint::Solid(*color, band))).collect()
            }
            _ => wordcraft_doc::effects::bands(-radius, 0.0, 1.0).into_iter().map(|(grow, alpha)| (grow, self.faded(alpha))).collect(),
        }
    }
    /// The colour and opacity this paint gives the point (`x`, `y`): stops blended, padded past
    /// the ends.
    pub fn at(&self, x: f32, y: f32) -> (Rgb, f32) {
        let (stops, t) = match self {
            Paint::Solid(c, a) => return (*c, *a),
            Paint::Linear { p0, p1, stops } => {
                let d = (p1.0 - p0.0, p1.1 - p0.1);
                (stops, ((x - p0.0) * d.0 + (y - p0.1) * d.1) / (d.0 * d.0 + d.1 * d.1).max(1e-6))
            }
            Paint::Radial { c, r, stops } => (stops, (x - c.0).hypot(y - c.1) / r.max(1e-6)),
            Paint::Box { from, to, stops } => {
                let way = |v: f32, near: (f32, f32), far: (f32, f32)| {
                    if v < near.0 { (near.0 - v) / (near.0 - far.0).max(1e-6) } else { (v - near.1).max(0.0) / (far.1 - near.1).max(1e-6) }
                };
                let across = way(x, (from.x, from.right()), (to.x, to.right()));
                (stops, across.max(way(y, (from.y, from.bottom()), (to.y, to.bottom()))))
            }
        };
        let (Some(first), Some(last)) = (stops.first(), stops.last()) else { return (Rgb::BLACK, 0.0) };
        let t = if t.is_finite() { t } else { 0.0 };
        let Some(i) = stops.iter().position(|s| s.0 >= t) else { return (last.1, last.2) };
        let Some(a) = i.checked_sub(1).and_then(|j| stops.get(j)) else { return (first.1, first.2) };
        let b = &stops[i];
        let f = if b.0 > a.0 { (t - a.0) / (b.0 - a.0) } else { 0.0 };
        let mix = |x: u8, y: u8| (f32::from(x) + (f32::from(y) - f32::from(x)) * f).round().clamp(0.0, 255.0) as u8;
        (Rgb(mix(a.1.0, b.1.0), mix(a.1.1, b.1.1), mix(a.1.2, b.1.2)), a.2 + (b.2 - a.2) * f)
    }
}

/// How many stops an eased gradient is drawn with.
const EASED: usize = 17;

/// A gradient of two colours as Word draws it in a shape: a cosine's ease from one to the other,
/// mixed in linear light (sampled from its PDFs). More stops are mixed as they are.
fn eased(stops: Vec<(f32, Rgb, f32)>) -> Vec<(f32, Rgb, f32)> {
    let [a, b] = stops.as_slice() else { return stops };
    if a.0 >= b.0 {
        return stops;
    }
    let linear = |v: u8| {
        let v = f32::from(v) / 255.0;
        if v <= 0.040_45 { v / 12.92 } else { ((v + 0.055) / 1.055).powf(2.4) }
    };
    let mix = |x: u8, y: u8, e: f32| {
        let v = linear(x) + (linear(y) - linear(x)) * e;
        let v = if v <= 0.003_130_8 { v * 12.92 } else { 1.055 * v.powf(1.0 / 2.4) - 0.055 };
        (v * 255.0).round().clamp(0.0, 255.0) as u8
    };
    (0..EASED)
        .map(|i| {
            let t = i as f32 / (EASED - 1) as f32;
            let e = (1.0 - (std::f32::consts::PI * t).cos()) / 2.0;
            (a.0 + (b.0 - a.0) * t, Rgb(mix(a.1.0, b.1.0, e), mix(a.1.1, b.1.1, e), mix(a.1.2, b.1.2, e)), a.2 + (b.2 - a.2) * e)
        })
        .collect()
}

/// How shape fill `fill` paints the shape's frame `frame` (#1500). A linear gradient runs across
/// the frame at its angle (`scaled`: the angle of the frame squashed to a square); a path
/// gradient runs from its focus rectangle to the frame's sides; a circular one from the middle of
/// the frame to its corners, whatever its focus (Word's PDFs draw it so).
/// `tileRect` and `flip` are kept but not drawn. `None` for no fill.
pub fn paint_for(fill: &wordcraft_doc::fill::Fill, frame: Rect) -> Option<Paint> {
    use wordcraft_doc::fill::{Fill, GradientKind, PathShape};
    let g = match fill.sanitized()? {
        Fill::Solid { color, transparency } => return Some(Paint::Solid(color, 1.0 - transparency / 100.0)),
        Fill::Gradient(g) => g,
    };
    let stops = g.stops.iter().map(|s| (s.pos / 100.0, s.color, 1.0 - s.transparency / 100.0)).collect();
    let stops = eased(stops);
    let (cx, cy) = (frame.x + frame.w / 2.0, frame.y + frame.h / 2.0);
    Some(match g.kind {
        GradientKind::Linear { angle, scaled } => {
            let (s, c) = angle.to_radians().sin_cos();
            // Scaled: the isolines of the square's gradient stretched with the frame.
            let (dx, dy) = if scaled && frame.w > 0.0 && frame.h > 0.0 { (c / frame.w, s / frame.h) } else { (c, s) };
            let len = dx.hypot(dy);
            let (dx, dy) = if len > 0.0 && len.is_finite() { (dx / len, dy / len) } else { (1.0, 0.0) };
            let half = (frame.w * dx.abs() + frame.h * dy.abs()) / 2.0;
            Paint::Linear { p0: (cx - dx * half, cy - dy * half), p1: (cx + dx * half, cy + dy * half), stops }
        }
        GradientKind::Path { shape: PathShape::Circle, .. } => Paint::Radial { c: (cx, cy), r: (frame.w.hypot(frame.h) / 2.0).max(0.01), stops },
        GradientKind::Path { focus: [l, t, r, b], .. } => {
            // Turned inside out it meets in the middle.
            let side = |lo: f32, size: f32, near: f32, far: f32| {
                let (a, b) = (lo + size * (near / 100.0).clamp(0.0, 1.0), lo + size * (1.0 - (far / 100.0).clamp(0.0, 1.0)));
                if a <= b { (a, b) } else { ((a + b) / 2.0, (a + b) / 2.0) }
            };
            let ((x0, x1), (y0, y1)) = (side(frame.x, frame.w, l, r), side(frame.y, frame.h, t, b));
            Paint::Box { from: Rect::new(x0, y0, x1 - x0, y1 - y0), to: frame, stops }
        }
    })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stroke {
    Solid,
    Dotted,
    Dashed,
    Double,
    /// Three thin lines side by side (a `triple` border).
    Triple,
    Wave,
    /// Word's border patterns (paragraph, cell and table borders): dots one width on, one off;
    /// dashes three on, one off; dash and dot.
    BorderDotted,
    BorderDashed,
    BorderDotDash,
}

impl Stroke {
    /// Dash and gap lengths, alternately, in line widths; `None` for the strokes that aren't
    /// dashed.
    pub fn dashes(self) -> Option<&'static [f32]> {
        match self {
            Stroke::Dotted => Some(&[1.0, 2.0]),
            Stroke::Dashed => Some(&[4.0, 2.0]),
            Stroke::BorderDotted => Some(&[1.0, 1.0]),
            Stroke::BorderDashed => Some(&[3.0, 1.0]),
            Stroke::BorderDotDash => Some(&[3.0, 1.0, 1.0, 1.0]),
            Stroke::Solid | Stroke::Double | Stroke::Triple | Stroke::Wave => None,
        }
    }
}
