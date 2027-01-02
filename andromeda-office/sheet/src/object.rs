//! What lies on or in the cells besides text: pictures, shapes, charts, sparklines, icons and filter buttons.

use crate::paint::{Ink, Painter, fill, letters, path, rgb};
use crate::text::{Face, PX, Set, set};
use gridcraft_chart::{Measure, Prim};
use gridcraft_engine::cmd::print::look::rgb_of;
use gridcraft_model::{Chart, Font, HAlign, Image, Shape, ShapeKind, ShapeTextAlign, ShapeTextAnchor, Sparkline, SparklineKind, Underline, Workbook};
use std::f32::consts::{FRAC_PI_2, PI, TAU};
use wordcraft_doc::graphic::PathSeg;
use wordcraft_doc::props::Rgb;
use wordcraft_geom::{Rect, Spin};
use wordcraft_layout::display::{Draw, Paint};

const GREEN: Rgb = Rgb(0x2e, 0xa0, 0x43);
const YELLOW: Rgb = Rgb(0xf2, 0xb1, 0x1b);
const RED: Rgb = Rgb(0xd9, 0x3a, 0x35);
const GREY: Rgb = Rgb(0x80, 0x80, 0x80);
const WHITE: Rgb = Rgb(255, 255, 255);

fn round(cx: f32, cy: f32, r: f32) -> Vec<PathSeg> {
    sector(cx, cy, r, 0.0, 0.0, TAU)
}

fn points(pts: &[(f32, f32)], close: bool) -> Vec<PathSeg> {
    let mut out: Vec<PathSeg> = pts.iter().enumerate().map(|(i, p)| if i == 0 { PathSeg::Move(p.0, p.1) } else { PathSeg::Line(p.0, p.1) }).collect();
    if close {
        out.push(PathSeg::Close);
    }
    out
}

/// A piece of a ring, its angles clockwise from the top.
fn sector(cx: f32, cy: f32, outer: f32, inner: f32, a0: f32, a1: f32) -> Vec<PathSeg> {
    let at = |r: f32, a: f32| (cx + r * a.sin(), cy - r * a.cos());
    let mut out = Vec::new();
    let arc = |r: f32, from: f32, to: f32, out: &mut Vec<PathSeg>| {
        let count = ((to - from).abs() / FRAC_PI_2).ceil().clamp(1.0, 8.0);
        let step = (to - from) / count;
        let h = 4.0 / 3.0 * (step / 4.0).tan() * r;
        for i in 0..count as usize {
            let (a, b) = (from + step * i as f32, from + step * (i + 1) as f32);
            let (p, q) = (at(r, a), at(r, b));
            out.push(PathSeg::Cubic(p.0 + h * a.cos(), p.1 + h * a.sin(), q.0 - h * b.cos(), q.1 - h * b.sin(), q.0, q.1));
        }
    };
    let full = (a1 - a0).abs() >= TAU - 1e-4;
    let start = at(outer, a0);
    if inner <= 0.0 && !full {
        out.push(PathSeg::Move(cx, cy));
        out.push(PathSeg::Line(start.0, start.1));
    } else {
        out.push(PathSeg::Move(start.0, start.1));
    }
    arc(outer, a0, a1, &mut out);
    if inner > 0.0 {
        let p = at(inner, a1);
        if full {
            out.push(PathSeg::Close);
            out.push(PathSeg::Move(p.0, p.1));
        } else {
            out.push(PathSeg::Line(p.0, p.1));
        }
        arc(inner, a1, a0, &mut out);
    }
    out.push(PathSeg::Close);
    out
}

/// The button a filtered heading has.
pub(crate) fn button(right: f32, top: f32, bottom: f32, k: f32, out: &mut Vec<Draw>) {
    let s = (16.0 * k).min(bottom - top - k).round();
    let (x, y) = (right - s - k, bottom - s - k);
    if s < 5.0 {
        return;
    }
    out.push(fill(x, y, s, s, Rgb(0xc4, 0xc4, 0xc4)));
    out.push(fill(x + 1.0, y + 1.0, s - 2.0, s - 2.0, Rgb(0xfa, 0xfa, 0xfa)));
    let (cx, cy, r) = (x + s / 2.0, y + s / 2.0, s * 0.2);
    out.push(path(points(&[(cx - r * 1.1, cy - r * 0.6), (cx + r * 1.1, cy - r * 0.6), (cx, cy + r * 0.8)], true), Some(Rgb(0x50, 0x50, 0x50)), None));
}

/// An icon of a conditional format's set. 0 is the lowest.
pub(crate) fn icon(set: &str, index: usize, x: f32, y: f32, s: f32, out: &mut Vec<Draw>) {
    let count = set.chars().next().and_then(|c| c.to_digit(10)).unwrap_or(3).max(2) as usize;
    let index = index.min(count - 1);
    let name = set.trim_start_matches(|c: char| c.is_ascii_digit());
    let (cx, cy, r) = (x + s / 2.0, y + s / 2.0, s / 2.0);
    let tone = match (count, index) {
        (_, 0) => RED,
        (n, i) if i + 1 == n => GREEN,
        (4, 1) | (5, 1) => Rgb(0xee, 0x7d, 0x2b),
        _ => YELLOW,
    };
    if name.starts_with("Arrows") {
        let part = index as f32 / (count - 1) as f32;
        // From down through level to up.
        let angle = PI * (1.0 - part);
        let color = if name.ends_with("Gray") { GREY } else { tone };
        let turn = |px: f32, py: f32| (cx + px * angle.cos() - py * angle.sin(), cy + px * angle.sin() + py * angle.cos());
        let shape = [(0.0, -0.95), (0.8, -0.1), (0.3, -0.1), (0.3, 0.95), (-0.3, 0.95), (-0.3, -0.1), (-0.8, -0.1)];
        let pts: Vec<(f32, f32)> = shape.iter().map(|(a, b)| turn(a * r * 0.95, b * r * 0.95)).collect();
        out.push(path(points(&pts, true), Some(color), None));
    } else if name.starts_with("TrafficLights") {
        let color = if count == 4 && index == 0 { Rgb(0x33, 0x33, 0x33) } else if count == 4 && index == 1 { RED } else { tone };
        if name == "TrafficLights2" {
            out.push(fill(x, y, s, s, Rgb(0x40, 0x40, 0x40)));
            out.push(path(round(cx, cy, r * 0.75), Some(color), None));
        } else {
            out.push(path(round(cx, cy, r * 0.92), Some(color), None));
        }
    } else if name == "RedToBlack" {
        let color = [Rgb(0x33, 0x33, 0x33), GREY, Rgb(0xf0, 0xa8, 0xa4), RED].get(index).copied().unwrap_or(GREY);
        out.push(path(round(cx, cy, r * 0.92), Some(color), None));
    } else if name == "Flags" {
        out.push(fill(x + s * 0.18, y + s * 0.05, s * 0.1, s * 0.9, GREY));
        out.push(path(points(&[(x + s * 0.28, y + s * 0.08), (x + s * 0.92, y + s * 0.32), (x + s * 0.28, y + s * 0.58)], true), Some(tone), None));
    } else if name == "Signs" {
        match index {
            0 => out.push(path(points(&[(cx, cy - r), (cx + r, cy), (cx, cy + r), (cx - r, cy)], true), Some(RED), None)),
            1 => out.push(path(points(&[(cx, cy - r * 0.9), (cx + r, cy + r * 0.85), (cx - r, cy + r * 0.85)], true), Some(YELLOW), None)),
            _ => out.push(path(round(cx, cy, r * 0.92), Some(GREEN), None)),
        }
    } else if name.starts_with("Symbols") {
        let ringed = name == "Symbols";
        let ink = if ringed {
            out.push(path(round(cx, cy, r * 0.95), Some(tone), None));
            WHITE
        } else {
            tone
        };
        let m = if ringed { 0.45 } else { 0.7 };
        let pen = (ink, (s * 0.15).max(1.0));
        match index {
            0 => {
                out.push(path(points(&[(cx - r * m, cy - r * m), (cx + r * m, cy + r * m)], false), None, Some(pen)));
                out.push(path(points(&[(cx + r * m, cy - r * m), (cx - r * m, cy + r * m)], false), None, Some(pen)));
            }
            1 => {
                out.push(fill(cx - s * 0.08, cy - r * m * 1.1, s * 0.16, r * m * 1.3, ink));
                out.push(fill(cx - s * 0.08, cy + r * m * 0.6, s * 0.16, s * 0.16, ink));
            }
            _ => out.push(path(points(&[(cx - r * m, cy), (cx - r * m * 0.2, cy + r * m * 0.8), (cx + r * m, cy - r * m * 0.8)], false), None, Some(pen))),
        }
    } else if name == "Rating" || name == "Boxes" {
        let bars = 4;
        let on = if count == 5 { index } else { index + 1 };
        for i in 0..bars {
            let color = if i < on { Rgb(0x3b, 0x6f, 0xc4) } else { Rgb(0xc8, 0xcd, 0xd6) };
            if name == "Boxes" {
                let (bx, by) = (if i % 2 == 0 { x } else { cx }, if i < 2 { cy } else { y });
                out.push(fill(bx + 0.5, by + 0.5, r - 1.0, r - 1.0, color));
            } else {
                let w = s / bars as f32;
                let h = s * (i + 1) as f32 / bars as f32 * 0.95;
                out.push(fill(x + w * i as f32, y + s - h, w * 0.8, h, color));
            }
        }
    } else if name == "Quarters" {
        out.push(path(round(cx, cy, r * 0.92), Some(WHITE), Some((Rgb(0x40, 0x40, 0x40), (s / 16.0).max(1.0)))));
        if index > 0 {
            out.push(path(sector(cx, cy, r * 0.92, 0.0, 0.0, TAU * index as f32 / 4.0), Some(Rgb(0x40, 0x40, 0x40)), None));
        }
    } else if name == "Stars" {
        let star = |k: f32| -> Vec<(f32, f32)> {
            (0..10)
                .map(|i| {
                    let a = PI / 5.0 * i as f32;
                    let q = if i % 2 == 0 { r } else { r * 0.42 } * k;
                    (cx + q * a.sin(), cy - q * a.cos())
                })
                .collect()
        };
        let gold = Rgb(0xe8, 0xa8, 0x17);
        if index > 0 {
            let whole = path(points(&star(0.95), true), Some(gold), None);
            out.push(if index == 1 { Draw::Clip { rect: Rect::new(x, y, r, s), items: vec![whole] } } else { whole });
        }
        out.push(path(points(&star(0.95), true), None, Some((gold, (s / 16.0).max(1.0)))));
    } else if name == "Triangles" {
        match index {
            0 => out.push(path(points(&[(cx - r * 0.85, cy - r * 0.45), (cx + r * 0.85, cy - r * 0.45), (cx, cy + r * 0.55)], true), Some(RED), None)),
            1 => out.push(fill(cx - r * 0.75, cy - r * 0.18, r * 1.5, r * 0.36, YELLOW)),
            _ => out.push(path(points(&[(cx - r * 0.85, cy + r * 0.45), (cx + r * 0.85, cy + r * 0.45), (cx, cy - r * 0.55)], true), Some(GREEN), None)),
        }
    } else {
        out.push(path(round(cx, cy, r * 0.92), Some(tone), None));
    }
}

/// A small chart inside a cell.
pub(crate) fn spark(wb: &Workbook, sheet: usize, s: &Sparkline, [x0, y0, x1, y1]: [f32; 4], k: f32, out: &mut Vec<Draw>) {
    let values = gridcraft_chart::values(wb, sheet, &s.source);
    let known: Vec<f64> = values.iter().flatten().copied().filter(|v| v.is_finite()).collect();
    if known.is_empty() {
        return;
    }
    let color = rgb(rgb_of(s.color, wb).unwrap_or([0x37, 0x60, 0x92]));
    let pad = 3.0 * k;
    let (x, y, w, h) = (x0 + pad, y0 + pad, x1 - x0 - 2.0 * pad, y1 - y0 - 2.0 * pad);
    if w < 2.0 || h < 2.0 {
        return;
    }
    let (mut low, mut high) = known.iter().fold((f64::INFINITY, f64::NEG_INFINITY), |(a, b), v| (a.min(*v), b.max(*v)));
    let count = values.len() as f32;
    if s.kind == SparklineKind::Line {
        if high - low < 1e-12 {
            (low, high) = (low - 1.0, high + 1.0);
        }
        let step = if count > 1.0 { w / (count - 1.0) } else { 0.0 };
        let mut run: Vec<(f32, f32)> = Vec::new();
        let mut runs = Vec::new();
        for (i, v) in values.iter().enumerate() {
            match v {
                Some(v) => run.push((x + step * i as f32, y + h * (1.0 - ((v - low) / (high - low)) as f32))),
                None => runs.push(std::mem::take(&mut run)),
            }
        }
        runs.push(run);
        for run in runs.iter().filter(|r| !r.is_empty()) {
            out.push(path(points(run, false), None, Some((color, 1.25 * k))));
            if s.markers || run.len() == 1 {
                out.extend(run.iter().map(|p| path(round(p.0, p.1, 1.8 * k), Some(color), None)));
            }
        }
        return;
    }
    let each = w / count;
    let gap = (each * 0.15).min(2.0 * k);
    let won = s.kind == SparklineKind::WinLoss;
    // A column stands on nothing, whatever the lowest is.
    (low, high) = if won { (-1.0, 1.0) } else { (low.min(0.0), high.max(0.0)) };
    let all = (high - low).max(1e-12);
    for (i, v) in values.iter().enumerate() {
        let Some(v) = v.filter(|v| *v != 0.0) else { continue };
        let v = if won { v.signum() } else { v };
        let (a, b) = ((1.0 - (v.max(0.0) - low) / all) as f32, (1.0 - (v.min(0.0) - low) / all) as f32);
        out.push(fill(x + each * i as f32 + gap, y + h * a, (each - 2.0 * gap).max(1.0), (h * (b - a)).max(1.0), color));
    }
}

struct Ruler;

fn chart_font(bold: bool) -> Font {
    Font { bold, ..Font::default() }
}

impl Measure for Ruler {
    fn text_width(&self, text: &str, size: f32, bold: bool) -> f32 {
        let font = Font { size: size / PX, ..chart_font(bold) };
        crate::text::width(&font, text)
    }
}

pub(crate) fn chart(wb: &Workbook, sheet: usize, c: &Chart, [x, y, w, h]: [f32; 4], k: f32, out: &mut Vec<Draw>) {
    let data = gridcraft_chart::resolve(wb, sheet, c);
    let prims = gridcraft_chart::render(c, &data, w / k, h / k, &Ruler);
    let solid = |c: [u8; 4]| Rgb(c[0], c[1], c[2]);
    let seen = |c: &Option<[u8; 4]>| c.filter(|c| c[3] > 0);
    let paint = |segs: Vec<PathSeg>, inside: Option<[u8; 4]>, line: Option<([u8; 4], f32)>, dash: bool| Draw::Path {
        segs,
        fill: inside.map(|c| Paint::Solid(solid(c), f32::from(c[3]) / 255.0)),
        stroke: line.map(|l| solid(l.0)),
        stroke_width: line.map_or(0.0, |l| l.1 * k),
        dash: if dash { vec![4.0 * k, 3.0 * k] } else { Vec::new() },
        cap: wordcraft_doc::connector::LineCap::default(),
    };
    let at = |p: &[f32; 2]| (x + p[0] * k, y + p[1] * k);
    let mut items = Vec::new();
    for prim in prims {
        match prim {
            Prim::Rect { x: a, y: b, w, h, fill, stroke, .. } => {
                let (l, t, r, d) = (x + a * k, y + b * k, x + (a + w) * k, y + (b + h) * k);
                items.push(paint(points(&[(l, t), (r, t), (r, d), (l, d)], true), seen(&fill), stroke, false));
            }
            Prim::Line { pts, color, width, dash } => {
                let pts: Vec<(f32, f32)> = pts.iter().map(at).collect();
                items.push(paint(points(&pts, false), None, Some((color, width)), dash));
            }
            Prim::Polygon { pts, fill, stroke } => {
                let pts: Vec<(f32, f32)> = pts.iter().map(at).collect();
                items.push(paint(points(&pts, true), Some(fill), stroke, false));
            }
            Prim::Wedge { cx, cy, r_outer, r_inner, a0, a1, fill, stroke } => {
                items.push(paint(sector(x + cx * k, y + cy * k, r_outer * k, r_inner * k, a0, a1), Some(fill), stroke, false));
            }
            Prim::Circle { cx, cy, r, fill, stroke } => {
                items.push(paint(round(x + cx * k, y + cy * k, r * k), seen(&fill), stroke, false));
            }
            Prim::Text { x: a, y: b, text, size, color, bold, align, valign, rotation } => {
                let font = Font { size: size / PX, ..chart_font(bold) };
                let block = set(&[(&text, Face::of(&font))], Set::default());
                let (px, py) = (x + a * k, y + b * k);
                let (w, h) = (block.width * k, block.height * k);
                let left = match align {
                    gridcraft_chart::HAlign::Left => 0.0,
                    gridcraft_chart::HAlign::Center => w / 2.0,
                    gridcraft_chart::HAlign::Right => w,
                };
                let up = match valign {
                    gridcraft_chart::VAlign::Top => 0.0,
                    gridcraft_chart::VAlign::Middle => h / 2.0,
                    gridcraft_chart::VAlign::Bottom => h,
                };
                let ink = Ink { color: solid(color), under: Underline::None, strike: false };
                let mut words = Vec::new();
                letters(&block, &[ink], px - left, py - up, w, HAlign::Left, k, &mut words);
                if rotation == 0.0 {
                    items.append(&mut words);
                } else {
                    items.push(Draw::Rotated { cx: px, cy: py, spin: Spin::new(rotation.to_degrees(), false, false), items: words });
                }
            }
        }
    }
    out.push(Draw::Clip { rect: Rect::new(x, y, w, h), items });
}

pub(crate) fn shape(wb: &Workbook, s: &Shape, [x, y, w, h]: [f32; 4], k: f32, out: &mut Vec<Draw>) {
    let box_only = s.kind == ShapeKind::TextBox;
    let inside = if s.format.no_fill { None } else { rgb_of(s.fill, wb).map(rgb).or(box_only.then_some(WHITE)) };
    let width = s.format.stroke_width_pt().map_or(1.0, |w| w as f32 * PX) * k;
    let line = if s.format.no_line { None } else { rgb_of(s.line, wb).map(rgb).or(box_only.then_some(Rgb(0xa0, 0xa0, 0xa0))).map(|c| (c, width.max(0.5))) };
    let (r, b) = (x + w, y + h);
    let segs = match s.kind {
        ShapeKind::Ellipse => {
            // A circle pulled to the box.
            let pull = |p: PathSeg| match p {
                PathSeg::Move(a, c) => PathSeg::Move(x + a * w, y + c * h),
                PathSeg::Line(a, c) => PathSeg::Line(x + a * w, y + c * h),
                PathSeg::Cubic(a, c, d, e, f, g) => PathSeg::Cubic(x + a * w, y + c * h, x + d * w, y + e * h, x + f * w, y + g * h),
                PathSeg::Close => PathSeg::Close,
            };
            round(0.5, 0.5, 0.5).into_iter().map(pull).collect()
        }
        ShapeKind::Triangle => points(&[(x + w / 2.0, y), (r, b), (x, b)], true),
        ShapeKind::Line | ShapeKind::Arrow => points(&[(x, y), (r, b)], false),
        ShapeKind::Ink => {
            let pts: Vec<(f32, f32)> = s
                .text
                .split(';')
                .filter_map(|p| p.split_once(','))
                .filter_map(|(a, c)| Some((x + a.trim().parse::<f32>().ok()? * k, y + c.trim().parse::<f32>().ok()? * k)))
                .collect();
            points(&pts, false)
        }
        ShapeKind::RoundedRectangle => {
            let q = w.min(h) * 0.1667;
            let c = q * 0.5523;
            vec![
                PathSeg::Move(x + q, y),
                PathSeg::Line(r - q, y),
                PathSeg::Cubic(r - q + c, y, r, y + q - c, r, y + q),
                PathSeg::Line(r, b - q),
                PathSeg::Cubic(r, b - q + c, r - q + c, b, r - q, b),
                PathSeg::Line(x + q, b),
                PathSeg::Cubic(x + q - c, b, x, b - q + c, x, b - q),
                PathSeg::Line(x, y + q),
                PathSeg::Cubic(x, y + q - c, x + q - c, y, x + q, y),
                PathSeg::Close,
            ]
        }
        _ => points(&[(x, y), (r, y), (r, b), (x, b)], true),
    };
    let open = matches!(s.kind, ShapeKind::Line | ShapeKind::Arrow | ShapeKind::Ink);
    let mut items = vec![path(segs, if open { None } else { inside }, line.or(open.then_some((Rgb(0, 0, 0), width))))];
    if s.kind == ShapeKind::Arrow {
        let a = h.atan2(w);
        let q = (width * 4.0).max(6.0 * k);
        let back = |d: f32| (r - q * (a + d).cos(), b - q * (a + d).sin());
        items.push(path(points(&[(r, b), back(0.4), back(-0.4)], true), Some(line.map_or(Rgb(0, 0, 0), |l| l.0)), None));
    }
    let worded = !open && !matches!(s.kind, ShapeKind::Icon) && !s.text.is_empty();
    if worded {
        let f = &s.format;
        let base = Font::default();
        let font = Font { name: f.font.clone().unwrap_or(base.name.clone()), size: f.font_size.unwrap_or(11.0), bold: f.bold, italic: f.italic, ..base };
        let pad = (9.6 * k, 4.8 * k);
        let room = ((w - 2.0 * pad.0) / k).max(1.0);
        let block = set(&[(&s.text, Face::of(&font))], Set { wrap: Some(room), rtl: f.rtl.then_some(true), ..Set::default() });
        let side = match f.align {
            Some(ShapeTextAlign::Center) => HAlign::Center,
            Some(ShapeTextAlign::Right) => HAlign::Right,
            Some(_) => HAlign::Left,
            None if box_only => HAlign::Left,
            None => HAlign::Center,
        };
        let free = h - 2.0 * pad.1 - block.height * k;
        let top = match f.anchor {
            Some(ShapeTextAnchor::Top) => 0.0,
            Some(ShapeTextAnchor::Bottom) => free,
            Some(_) => free / 2.0,
            None if box_only => 0.0,
            None => free / 2.0,
        };
        let other = if box_only || inside.is_none() { [0; 3] } else { [255; 3] };
        let color = rgb(f.text_color.and_then(|c| rgb_of(c, wb)).unwrap_or(other));
        letters(&block, &[Ink { color, under: Underline::None, strike: false }], x + pad.0, y + pad.1 + top, room * k, side, k, &mut items);
    }
    if s.rotation == 0.0 {
        out.append(&mut items);
    } else {
        out.push(Draw::Rotated { cx: x + w / 2.0, cy: y + h / 2.0, spin: Spin::new(s.rotation, false, false), items });
    }
}

impl Painter {
    pub(crate) fn photo(&mut self, i: &Image, [x, y, w, h]: [f32; 4], out: &mut Vec<Draw>) {
        let key = std::sync::Arc::as_ptr(&i.data) as usize;
        let doc = &mut self.doc;
        let name = self.photos.entry(key).or_insert_with(|| {
            let ext = match i.mime.rsplit('/').next().unwrap_or_default() {
                "jpeg" | "jpg" => "jpg",
                "gif" => "gif",
                "bmp" => "bmp",
                "tiff" => "tiff",
                "webp" => "webp",
                "x-emf" | "emf" => "emf",
                "x-wmf" | "wmf" => "wmf",
                _ => "png",
            };
            Some(doc.add_media(i.data.as_ref().clone(), ext))
        });
        let Some(media) = name.clone() else { return };
        out.push(Draw::Image {
            rect: Rect::new(x, y, w, h),
            media,
            link: None,
            crop: [0.0; 4],
            alpha: 1.0,
            alt: String::new(),
            fx: wordcraft_doc::picfx::PicFx::default(),
            decorative: true,
        });
    }
}
