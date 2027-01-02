//! A part of a sheet as pixels. Everything is placed in pixels of the picture and every line of the grid on a whole
//! one, so lines are as sharp at any zoom as they are at 100 %.

use crate::object;
use crate::text::{Block, Face, Kept, PX, Set, set};
use gridcraft_core::{CellRef, MAX_COLS, MAX_ROWS, RangeRef, Value};
use gridcraft_engine::cf::{CfCache, CfLook};
use gridcraft_engine::cmd::print::look::{Look, cell_look, rgb_of};
use gridcraft_engine::display;
use gridcraft_model::{Alignment, BorderLine, BorderStyle, Color, HAlign, LineIndex, ReadingOrder, Sheet, Style, StyleId, Underline, VAlign, Workbook};
use std::collections::HashMap;
use std::sync::Arc;
use wordcraft_doc::Document;
use wordcraft_doc::graphic::PathSeg;
use wordcraft_doc::props::Rgb;
use wordcraft_geom::{Rect, Spin};
use wordcraft_layout::display::{Draw, Paint, Stroke};
use wordcraft_render::RenderOptions;

/// Space between a cell's edge and its text.
const PAD: f32 = 2.0;
/// The grid line takes the last pixel of a cell.
const GRID: f32 = 1.0;
const INDENT: f32 = 9.0;
/// No picture is asked for that is larger than this on a side.
const MOST: u32 = 8192;
/// How far to the side text is looked for that reaches into the picture.
const REACH: u32 = 400;

const LINES: Rgb = Rgb(0xd9, 0xd9, 0xd9);

pub(crate) fn rgb(c: [u8; 3]) -> Rgb {
    Rgb(c[0], c[1], c[2])
}

pub(crate) fn fill(x: f32, y: f32, w: f32, h: f32, color: Rgb) -> Draw {
    Draw::Fill { rect: Rect::new(x, y, w, h), color, alpha: 1.0, text_bg: false }
}

pub(crate) fn path(segs: Vec<PathSeg>, paint: Option<Rgb>, line: Option<(Rgb, f32)>) -> Draw {
    Draw::Path {
        segs,
        fill: paint.map(Paint::solid),
        stroke: line.map(|l| l.0),
        stroke_width: line.map_or(0.0, |l| l.1),
        dash: Vec::new(),
        cap: wordcraft_doc::connector::LineCap::default(),
    }
}

/// How a run of text looks besides its letters.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Ink {
    pub color: Rgb,
    pub under: Underline,
    pub strike: bool,
}

/// Puts set text at a place. `x` is the left edge of its box, `y` the top; `inside` is how wide the box is.
pub(crate) fn letters(block: &Block, inks: &[Ink], x: f32, y: f32, inside: f32, side: HAlign, k: f32, out: &mut Vec<Draw>) {
    let mut down = y;
    for line in &block.lines {
        let free = inside - line.width * k;
        let left = x + match side {
            HAlign::Right => free,
            HAlign::Center | HAlign::CenterAcross => free / 2.0,
            _ => 0.0,
        };
        let base = (down + line.up * k).round();
        for p in &line.pieces {
            let Some(ink) = inks.get(p.run).or(inks.first()) else { continue };
            let at = left + p.x * k;
            let on = base - p.lift * k;
            out.push(Draw::Glyphs {
                face: p.face,
                size: p.size * k,
                glyphs: p.glyphs.iter().map(|g| (g.0, at + g.1 * k, on + g.2 * k)).collect(),
                color: ink.color,
                alpha: 1.0,
                synth_bold: p.bold,
                synth_italic: p.italic,
                text: String::new(),
                link: None,
                ranges: Vec::new(),
                text_bg: None,
                x_scale: p.stretch,
            });
            let thick = (p.size * k / 16.0).max(1.0).round();
            if ink.under != Underline::None {
                let accounting = matches!(ink.under, Underline::SingleAccounting | Underline::DoubleAccounting);
                let low = if accounting { base + line.down * k - thick * 2.0 } else { base + (p.size * k * 0.12).max(1.0) }.round();
                out.push(fill(at, low, p.width * k, thick, ink.color));
                if matches!(ink.under, Underline::Double | Underline::DoubleAccounting) {
                    out.push(fill(at, low + thick * 2.0, p.width * k, thick, ink.color));
                }
            }
            if ink.strike {
                out.push(fill(at, (on - p.size * k * 0.27).round(), p.width * k, thick, ink.color));
            }
        }
        down += line.height() * k;
    }
}

/// What is known of a sheet between two changes.
struct Seen {
    sheet: Arc<Sheet>,
    rows: LineIndex,
    cols: LineIndex,
    cf: CfCache,
    /// No tables and no conditional formats: a cell looks as its own style says.
    plain: bool,
}

/// Draws sheets, and remembers what it worked out for them.
pub struct Painter {
    pub(crate) doc: Document,
    pub(crate) kept: Kept,
    seen: HashMap<usize, Seen>,
    faces: HashMap<StyleId, Face>,
    /// Which change of the workbook `seen` and `faces` are of.
    turn: u64,
    pub(crate) photos: HashMap<usize, Option<String>>,
}

impl Default for Painter {
    fn default() -> Self {
        Self { doc: Document::default(), kept: Kept::default(), seen: HashMap::new(), faces: HashMap::new(), turn: 0, photos: HashMap::new() }
    }
}

/// The part of a sheet to draw.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct View {
    /// Pixels of the picture for a pixel of the sheet.
    pub scale: f64,
    /// Where the picture starts, in its own pixels from the sheet's top left corner.
    pub x: f64,
    pub y: f64,
    pub w: u32,
    pub h: u32,
}

/// Where lines stand in the picture.
struct Place<'a> {
    rows: &'a LineIndex,
    cols: &'a LineIndex,
    v: View,
}

impl Place<'_> {
    fn x(&self, col: u32) -> f32 {
        ((self.cols.start(col) * self.v.scale).round() - self.v.x) as f32
    }
    fn y(&self, row: u32) -> f32 {
        ((self.rows.start(row) * self.v.scale).round() - self.v.y) as f32
    }
    /// Left, top, right and bottom of cells.
    fn of(&self, r: RangeRef) -> [f32; 4] {
        [self.x(r.start.col), self.y(r.start.row), self.x(r.end.col + 1), self.y(r.end.row + 1)]
    }
}

/// A cell whose text is to be drawn.
struct Text {
    at: CellRef,
    range: RangeRef,
    merged: bool,
}

impl Painter {
    fn see(&mut self, wb: &Workbook, turn: u64, sheet: usize) -> Option<()> {
        if self.turn != turn {
            self.seen.clear();
            self.faces.clear();
            self.turn = turn;
        }
        if !self.seen.contains_key(&sheet) {
            let sh = wb.sheets.get(sheet)?;
            self.seen.insert(
                sheet,
                Seen {
                    sheet: sh.clone(),
                    rows: LineIndex::new(&sh.rows, sh.default_row_height, MAX_ROWS),
                    cols: LineIndex::new(&sh.cols, sh.default_col_width, MAX_COLS),
                    cf: CfCache::new(),
                    plain: sh.tables.is_empty() && sh.cond_formats.is_empty(),
                },
            );
        }
        Some(())
    }

    /// Where the rows and columns of a sheet start.
    pub fn lines(&mut self, wb: &Workbook, turn: u64, sheet: usize) -> Option<(&LineIndex, &LineIndex)> {
        self.see(wb, turn, sheet)?;
        self.seen.get(&sheet).map(|s| (&s.rows, &s.cols))
    }

    /// Draws a part of a sheet: blue, green, red, alpha for each pixel.
    pub fn draw(&mut self, wb: &Workbook, turn: u64, sheet: usize, v: View) -> Option<Vec<u8>> {
        if v.w == 0 || v.h == 0 || v.w > MOST || v.h > MOST || !(0.05..=16.0).contains(&v.scale) || !v.x.is_finite() || !v.y.is_finite() {
            return None;
        }
        let items = self.items(wb, turn, sheet, v)?;
        let area = Rect::new(0.0, 0.0, v.w as f32, v.h as f32);
        let options = RenderOptions { baseline_snap: true, hinting: true, ..RenderOptions::default() };
        let mut drawn = wordcraft_render::render_items(&self.doc, &items, area, 1.0, &options);
        if (drawn.width, drawn.height) != (v.w, v.h) {
            return None;
        }
        for pixel in drawn.pixels.as_chunks_mut::<4>().0 {
            pixel.swap(0, 2);
        }
        Some(drawn.pixels)
    }

    /// What is on a part of a sheet.
    pub fn items(&mut self, wb: &Workbook, turn: u64, sheet: usize, v: View) -> Option<Vec<Draw>> {
        self.see(wb, turn, sheet)?;
        let mut seen = self.seen.remove(&sheet)?;
        let out = self.sheet(wb, sheet, &mut seen, v);
        self.seen.insert(sheet, seen);
        Some(out)
    }

    fn sheet(&mut self, wb: &Workbook, si: usize, seen: &mut Seen, v: View) -> Vec<Draw> {
        let Seen { sheet, rows, cols, cf, plain } = seen;
        let sh: &Sheet = sheet;
        let p = Place { rows, cols, v };
        let k = v.scale as f32;
        let (w, h) = (v.w as f32, v.h as f32);
        let mut out = vec![fill(0.0, 0.0, w, h, Rgb(255, 255, 255))];

        // One line more on each side: borders reach over.
        let first = CellRef::new(rows.at(v.y / v.scale).saturating_sub(1), cols.at(v.x / v.scale).saturating_sub(1));
        let last = CellRef::new(
            (rows.at((v.y + f64::from(v.h)) / v.scale) + 1).min(MAX_ROWS - 1),
            (cols.at((v.x + f64::from(v.w)) / v.scale) + 1).min(MAX_COLS - 1),
        );
        let area = RangeRef::new(first, last);
        let rs: Vec<u32> = rows.visible(first.row, last.row).collect();
        let cs: Vec<u32> = cols.visible(first.col, last.col).collect();
        let xs: Vec<(f32, f32)> = cs.iter().map(|c| (p.x(*c), p.x(c + 1))).collect();
        let ys: Vec<(f32, f32)> = rs.iter().map(|r| (p.y(*r), p.y(r + 1))).collect();
        let merges: Vec<RangeRef> = sh.merges.iter().filter(|m| m.intersects(&area)).copied().collect();

        let look = |c: CellRef, cf: &mut CfCache| -> Option<Look> {
            if *plain {
                let id = sh.style_id(c);
                if id == StyleId::default() {
                    return None;
                }
                let style = wb.styles.get(id);
                if *style == Style::default() {
                    return None;
                }
            }
            Some(cell_look(wb, si, sh, c, cf))
        };
        let mut looks: Vec<Option<Look>> = Vec::with_capacity(rs.len() * cs.len());
        for r in &rs {
            for c in &cs {
                // The cells of a merged block look as its first does.
                let at = CellRef::new(*r, *c);
                let from = merges.iter().find(|m| m.contains(at)).map_or(at, |m| m.start);
                let mut l = look(from, cf);
                if from != at {
                    // Its borders are each cell's own.
                    let own = wb.styles.get(sh.style_id(at)).borders;
                    if let Some(l) = &mut l {
                        l.style.borders = own;
                        l.cf = None;
                    }
                }
                looks.push(l);
            }
        }
        let wide = cs.len();
        let get = |r: usize, c: usize| looks.get(r * wide + c).and_then(Option::as_ref);

        // Grounds.
        let mut grid = Vec::new();
        for (ri, (y0, y1)) in ys.iter().enumerate() {
            let mut open: Option<(f32, f32, Rgb)> = None;
            for (ci, (x0, x1)) in xs.iter().enumerate() {
                let ground = get(ri, ci).and_then(|l| l.fill).map(rgb);
                if let Some(g) = ground {
                    match &mut open {
                        Some(o) if o.2 == g && (o.1 - x0).abs() < 0.5 => o.1 = *x1,
                        _ => {
                            if let Some((a, b, c)) = open.replace((*x0, *x1, g)) {
                                out.push(fill(a, *y0, b - a, y1 - y0, c));
                            }
                        }
                    }
                } else if let Some((a, b, c)) = open.take() {
                    out.push(fill(a, *y0, b - a, y1 - y0, c));
                }
            }
            if let Some((a, b, c)) = open {
                out.push(fill(a, *y0, b - a, y1 - y0, c));
            }
        }

        // Bars and icons of conditional formats.
        let mut shift: HashMap<CellRef, f32> = HashMap::new();
        for (ri, (r, (y0, y1))) in rs.iter().zip(&ys).enumerate() {
            for (ci, (c, (x0, x1))) in cs.iter().zip(&xs).enumerate() {
                let Some(Look { cf: Some(f), style, .. }) = get(ri, ci) else { continue };
                if let Some(moved) = marks(f, style, [*x0, *y0, *x1, *y1], k, &mut out) {
                    shift.insert(CellRef::new(*r, *c), moved);
                }
            }
        }

        // Which cells have text that is seen here.
        let mut texts: Vec<Text> = Vec::new();
        let filled = |c: CellRef| sh.value_ref(c).is_some_and(|v| !v.is_empty());
        let in_merge = |c: CellRef| merges.iter().find(|m| m.contains(c)).copied();
        for r in &rs {
            let one = |col: u32| {
                let at = CellRef::new(*r, col);
                (filled(at) && in_merge(at).is_none()).then(|| Text { at, range: RangeRef::cell(at), merged: false })
            };
            let before = (first.col.saturating_sub(REACH)..first.col).rev().find(|c| filled(CellRef::new(*r, *c)));
            texts.extend(before.and_then(one));
            texts.extend(cs.iter().filter_map(|c| one(*c)));
            let end = sh.used_range().map_or(0, |u| u.end.col).min(last.col + REACH);
            let after = (last.col + 1..=end.max(last.col)).find(|c| filled(CellRef::new(*r, *c)));
            texts.extend(after.and_then(one));
        }
        for m in &merges {
            if filled(m.start) {
                texts.push(Text { at: m.start, range: *m, merged: true });
            }
        }
        // Where text runs over the line between two cells.
        let mut over: Vec<(u32, f32, f32)> = Vec::new();
        let mut words = Vec::new();
        for t in &texts {
            let l = look(t.at, cf);
            let normal;
            let style = if let Some(l) = &l {
                &l.style
            } else {
                normal = Style::default();
                &normal
            };
            if l.as_ref().and_then(|l| l.cf.as_ref()).is_some_and(|f| f.hide_value) {
                continue;
            }
            let moved = shift.get(&t.at).copied().unwrap_or(0.0);
            self.cell(wb, sh, t, style, l.is_some().then(|| sh.style_id(t.at)), moved, &p, k, &merges, &mut over, &mut words);
        }

        // Grid lines: not where there is a ground, nor inside merged cells, nor under text that runs on.
        if sh.show_gridlines {
            let line = k.round().max(1.0);
            let bare = |r: usize, c: usize| get(r, c).is_none_or(|l| l.fill.is_none());
            for (ri, (r, (_, y1))) in rs.iter().zip(&ys).enumerate() {
                let mut from: Option<f32> = None;
                for (ci, (c, (x0, x1))) in cs.iter().zip(&xs).enumerate() {
                    let cut = merges.iter().any(|m| m.contains(CellRef::new(*r, *c)) && m.end.row > *r);
                    if bare(ri, ci) && !cut {
                        from.get_or_insert(*x0);
                        if ci + 1 == wide
                            && let Some(f) = from.take()
                        {
                            grid.push(fill(f, y1 - line, x1 - f, line, LINES));
                        }
                    } else if let Some(f) = from.take() {
                        grid.push(fill(f, y1 - line, x0 - f, line, LINES));
                    }
                }
            }
            for (ci, (c, (_, x1))) in cs.iter().zip(&xs).enumerate() {
                let mut from: Option<f32> = None;
                let count = rs.len();
                for (ri, (r, (y0, y1))) in rs.iter().zip(&ys).enumerate() {
                    let cut = merges.iter().any(|m| m.contains(CellRef::new(*r, *c)) && m.end.col > *c)
                        || over.iter().any(|o| o.0 == *r && o.1 < *x1 - 0.5 && o.2 > *x1 + 0.5);
                    if bare(ri, ci) && !cut {
                        from.get_or_insert(*y0);
                        if ri + 1 == count
                            && let Some(f) = from.take()
                        {
                            grid.push(fill(x1 - line, f, line, y1 - f, LINES));
                        }
                    } else if let Some(f) = from.take() {
                        grid.push(fill(x1 - line, f, line, y0 - f, LINES));
                    }
                }
            }
        }
        out.splice(1..1, grid);

        // Borders. A line between two cells is the heavier of what the two say.
        let none = BorderLine::default();
        let side = |r: usize, c: usize, f: fn(&gridcraft_model::Borders) -> BorderLine| get(r, c).map_or(none, |l| f(&l.style.borders));
        let inner = |r: u32, c: u32, down: bool| {
            merges.iter().any(|m| m.contains(CellRef::new(r, c)) && if down { m.end.row > r } else { m.end.col > c })
        };
        for (ri, (r, (_, y1))) in rs.iter().zip(&ys).enumerate() {
            let mut open: Option<(f32, f32, BorderLine)> = None;
            for (ci, (c, (x0, x1))) in cs.iter().zip(&xs).enumerate() {
                let mut b = heavier(side(ri, ci, |b| b.bottom), if ri + 1 < rs.len() { side(ri + 1, ci, |b| b.top) } else { none });
                if inner(*r, *c, true) {
                    b = none;
                }
                match &mut open {
                    Some(o) if o.2 == b && !b.is_none() => o.1 = *x1,
                    _ => {
                        if let Some((a, e, l)) = open.take() {
                            edge(wb, l, a, e, *y1, false, k, &mut out);
                        }
                        if !b.is_none() {
                            open = Some((*x0, *x1, b));
                        }
                    }
                }
            }
            if let Some((a, e, l)) = open {
                edge(wb, l, a, e, *y1, false, k, &mut out);
            }
        }
        for (ci, (c, (_, x1))) in cs.iter().zip(&xs).enumerate() {
            let mut open: Option<(f32, f32, BorderLine)> = None;
            for (ri, (r, (y0, y1))) in rs.iter().zip(&ys).enumerate() {
                let mut b = heavier(side(ri, ci, |b| b.right), if ci + 1 < wide { side(ri, ci + 1, |b| b.left) } else { none });
                if inner(*r, *c, false) {
                    b = none;
                }
                match &mut open {
                    Some(o) if o.2 == b && !b.is_none() => o.1 = *y1,
                    _ => {
                        if let Some((a, e, l)) = open.take() {
                            edge(wb, l, a, e, *x1, true, k, &mut out);
                        }
                        if !b.is_none() {
                            open = Some((*y0, *y1, b));
                        }
                    }
                }
            }
            if let Some((a, e, l)) = open {
                edge(wb, l, a, e, *x1, true, k, &mut out);
            }
        }
        // The edges of the first row and column have nothing before them.
        for (ri, (y0, y1)) in ys.iter().enumerate().filter(|_| cs.first() == Some(&0)) {
            edge(wb, side(ri, 0, |b| b.left), *y0, *y1, p.x(0) + k.round().max(1.0), true, k, &mut out);
        }
        for (ci, (x0, x1)) in xs.iter().enumerate().filter(|_| rs.first() == Some(&0)) {
            edge(wb, side(0, ci, |b| b.top), *x0, *x1, p.y(0) + k.round().max(1.0), false, k, &mut out);
        }
        for (ri, (r, (y0, y1))) in rs.iter().zip(&ys).enumerate() {
            for (ci, (c, (x0, x1))) in cs.iter().zip(&xs).enumerate() {
                let Some(l) = get(ri, ci) else { continue };
                let b = l.style.borders;
                if b.diag_down.is_none() && b.diag_up.is_none() {
                    continue;
                }
                let whole = in_merge(CellRef::new(*r, *c));
                if whole.is_some_and(|m| m.start != CellRef::new(*r, *c)) {
                    continue;
                }
                let [x0, y0, x1, y1] = whole.map_or([*x0, *y0, *x1, *y1], |m| p.of(m));
                for (b, ya, yb) in [(b.diag_down, y0, y1), (b.diag_up, y1, y0)] {
                    if !b.is_none() {
                        out.push(Draw::Line {
                            x0,
                            y0: ya,
                            x1,
                            y1: yb,
                            width: b.style.width().max(1.0) * k,
                            color: rgb(rgb_of(b.color, wb).unwrap_or([0; 3])),
                            stroke: Stroke::Solid,
                            alpha: 1.0,
                            text_bg: None,
                        });
                    }
                }
            }
        }
        out.append(&mut words);

        for (r, (y0, y1)) in rs.iter().zip(&ys) {
            for (c, (_, x1)) in cs.iter().zip(&xs) {
                let at = CellRef::new(*r, *c);
                if sh.has_filter_button(at) {
                    object::button(*x1, *y0, *y1, k, &mut out);
                }
                if sh.comments.contains_key(&at) {
                    let s = (6.0 * k).round();
                    let x = x1 - k.round().max(1.0);
                    out.push(path(vec![PathSeg::Move(x - s, *y0), PathSeg::Line(x, *y0), PathSeg::Line(x, y0 + s), PathSeg::Close], Some(Rgb(0xe0, 0x1b, 0x24)), None));
                }
            }
        }
        for s in sh.sparklines.iter().filter(|s| area.contains(s.cell)) {
            let range = in_merge(s.cell).unwrap_or(RangeRef::cell(s.cell));
            object::spark(wb, si, s, p.of(range), k, &mut out);
        }
        let origin = |a: &gridcraft_model::Anchor| {
            let x = (f64::from(a.dx) + cols.start(a.cell.col)) * v.scale - v.x;
            let y = (f64::from(a.dy) + rows.start(a.cell.row)) * v.scale - v.y;
            [x as f32, y as f32, a.width * k, a.height * k]
        };
        let seen_here = |b: &[f32; 4]| b[0] < w + 40.0 && b[1] < h + 40.0 && b[0] + b[2] > -40.0 && b[1] + b[3] > -40.0;
        for s in &sh.shapes {
            let b = origin(&s.anchor);
            if seen_here(&b) || s.rotation != 0.0 {
                object::shape(wb, s, b, k, &mut out);
            }
        }
        for i in &sh.images {
            let b = origin(&i.anchor);
            if seen_here(&b) {
                self.photo(i, b, &mut out);
            }
        }
        for c in &sh.charts {
            let b = origin(&c.anchor);
            if seen_here(&b) {
                object::chart(wb, si, c, b, k, &mut out);
            }
        }
        out
    }

    /// The text of one cell.
    #[allow(clippy::too_many_arguments)]
    fn cell(
        &mut self,
        wb: &Workbook,
        sh: &Sheet,
        t: &Text,
        style: &Style,
        id: Option<StyleId>,
        moved: f32,
        p: &Place<'_>,
        k: f32,
        merges: &[RangeRef],
        over: &mut Vec<(u32, f32, f32)>,
        out: &mut Vec<Draw>,
    ) {
        let Some(value) = sh.value_ref(t.at) else { return };
        if !sh.show_zeros && matches!(value, Value::Number(n) if *n == 0.0) {
            return;
        }
        let code = style.num_fmt.as_str();
        let formula = sh.show_formulas && sh.cell(t.at).is_some_and(|c| c.formula.is_some());
        let shown = if formula { None } else { Some(display::format_in(value, code, wb, wb.region)) };
        let (mut text, color, repeat) = match shown {
            Some(f) => (f.text, f.color, f.fill),
            None => (display::cell_text(wb, sh, t.at), None, None),
        };
        if text.is_empty() {
            return;
        }
        let number = !formula && matches!(value, Value::Number(_));
        let face = match id.filter(|i| *i == sh.style_id(t.at) && wb.styles.get(*i).font == style.font) {
            Some(i) => self.faces.entry(i).or_insert_with(|| Face::of(&style.font)).clone(),
            None => Face::of(&style.font),
        };
        let ink = Ink {
            color: rgb(color.and_then(|c| c.rgb()).or_else(|| rgb_of(style.font.color, wb)).unwrap_or([0; 3])),
            under: style.font.underline,
            strike: style.font.strike,
        };
        let a: Alignment = style.align;
        let side = match a.h {
            HAlign::General => match value {
                _ if formula => HAlign::Left,
                Value::Number(_) => HAlign::Right,
                Value::Bool(_) | Value::Error(_) => HAlign::Center,
                _ => HAlign::Left,
            },
            h => h,
        };
        let [mut x0, y0, mut x1, y1] = p.of(t.range);
        if a.h == HAlign::CenterAcross && !t.merged {
            let mut c = t.at.col + 1;
            while c < MAX_COLS {
                let at = CellRef::new(t.at.row, c);
                let empty = sh.value_ref(at).is_none_or(Value::is_empty);
                if !empty || wb.styles.get(sh.style_id(at)).align.h != HAlign::CenterAcross {
                    break;
                }
                c += 1;
            }
            x1 = p.x(c);
        }
        if y1 - y0 < 1.0 || x1 - x0 < 1.0 {
            return;
        }
        let indent = f32::from(a.indent) * INDENT;
        let (before, after) = match side {
            HAlign::Right => (0.0, indent),
            HAlign::Distributed => (indent, indent),
            HAlign::Center | HAlign::CenterAcross => (0.0, 0.0),
            _ => (indent, 0.0),
        };
        x0 += moved * k;
        // How much room the letters have, in pixels of the sheet.
        let width = (x1 - x0) / k - GRID;
        let room = (width - 2.0 * PAD - before - after).max(1.0);
        let tall = (y1 - y0) / k - GRID;
        let rtl = match a.reading_order {
            Some(ReadingOrder::RightToLeft) => Some(true),
            Some(ReadingOrder::LeftToRight) => Some(false),
            _ => None,
        };
        let stacked = a.rotation == 255;
        let turned = !stacked && a.rotation != 0;
        let wraps = !number && (a.wrap || matches!(side, HAlign::Justify | HAlign::Distributed) || matches!(a.v, VAlign::Justify | VAlign::Distributed));

        let mut block = if stacked {
            let apart: String = text.chars().flat_map(|c| [c, '\n']).collect();
            Arc::new(set(&[(apart.trim_end_matches('\n'), face.clone())], Set { rtl, ..Set::default() }))
        } else if wraps {
            let limit = if turned && a.rotation.abs() == 90 { tall - 2.0 } else { room };
            let how = Set { wrap: Some(limit.max(1.0)), justify: side == HAlign::Justify, spread: side == HAlign::Distributed, rtl };
            Arc::new(set(&[(&text, face.clone())], how))
        } else {
            self.kept.plain(&text.replace('\n', ""), &face, rtl)
        };

        let mut size = 1.0;
        // A number may fill the margins too before it turns into signs.
        let most = (width - before - after).max(1.0);
        if number && !turned && !stacked {
            if block.width > most && a.shrink {
                size = room / block.width;
            } else if block.width > most {
                // General gives up digits before it gives up.
                let mut fits = None;
                if let (Value::Number(n), "General" | "@") = (value, code) {
                    let mut count = text.chars().count().min(11);
                    while count > 1 && fits.is_none() {
                        count -= 1;
                        let Some(less) = gridcraft_numfmt::format_general_fit_in(*n, count, wb.region) else { break };
                        let b = self.kept.plain(&less, &face, rtl);
                        if b.width <= most && less.chars().any(|c| c.is_ascii_digit()) {
                            fits = Some(b);
                        }
                    }
                }
                block = fits.unwrap_or_else(|| {
                    let one = self.kept.plain("#", &face, None).width.max(1.0);
                    let count = (room / one).floor().max(1.0) as usize;
                    self.kept.plain(&"#".repeat(count.min(255)), &face, None)
                });
            } else if let Some((c, at)) = repeat
                && at <= text.len()
                && text.is_char_boundary(at)
            {
                let one = self.kept.plain(&c.to_string(), &face, None).width.max(0.5);
                let count = ((room - block.width) / one).floor().max(0.0) as usize;
                if c == ' ' {
                    // Blanks would only be measured: the two sides go to the two edges.
                    let (l, r) = text.split_at(at);
                    let (l, r) = (self.kept.plain(l, &face, rtl), self.kept.plain(r, &face, rtl));
                    let y = upright(a.v, y0, y1, l.height.max(r.height) * k, k);
                    let (left, inside) = (x0 + PAD * k, room * k);
                    letters(&l, &[ink], left, y, inside, HAlign::Left, k, out);
                    letters(&r, &[ink], left, y, inside, HAlign::Right, k, out);
                    return;
                }
                text.insert_str(at, &c.to_string().repeat(count.min(1000)));
                block = self.kept.plain(&text, &face, rtl);
            }
        } else if a.shrink && !wraps && !turned && !stacked && block.width > room {
            size = room / block.width;
        } else if side == HAlign::Fill && !number && block.width > 0.0 {
            let count = (room / block.width).floor().max(1.0) as usize;
            block = self.kept.plain(&text.repeat(count.min(1000)), &face, rtl);
        }

        let k2 = k * size;
        let mut draws = Vec::new();
        if turned {
            let angle = f32::from(a.rotation);
            let (s, c) = angle.to_radians().abs().sin_cos();
            let (bw, bh) = (block.width * k2, block.height * k2);
            let (ow, oh) = (bw * c + bh * s, bw * s + bh * c);
            let inside = (x1 - x0) - GRID * k;
            let left = match side {
                HAlign::Right => x0 + inside - ow - (PAD + after) * k,
                HAlign::Center | HAlign::CenterAcross => x0 + (inside - ow) / 2.0,
                _ => x0 + (PAD + before) * k,
            };
            let top = upright(a.v, y0, y1, oh, k);
            let (cx, cy) = (left + ow / 2.0, top + oh / 2.0);
            let mut items = Vec::new();
            letters(&block, &[ink], cx - bw / 2.0, cy - bh / 2.0, bw, HAlign::Left, k2, &mut items);
            draws.push(Draw::Rotated { cx, cy, spin: Spin::new(-angle, false, false), items });
            if oh > y1 - y0 || ow > x1 - x0 {
                let free = Rect::new(-1e5, y0, 2e5, y1 - y0 - GRID * k);
                draws = vec![Draw::Clip { rect: free, items: draws }];
            }
            out.append(&mut draws);
            return;
        }
        let side = if stacked && a.h == HAlign::General { HAlign::Center } else { side };
        let (left, inside) = (x0 + (PAD + before) * k, room * k);
        // Text taller than its cell shows its start, whatever side it is set to.
        let y = upright(a.v, y0, y1, block.height * k2, k);
        letters(&block, &[ink], left, y, inside, side, k2, &mut draws);

        // How far to each side it may run.
        let (mut from, mut to) = (x0 - moved * k, x1 - GRID * k);
        let bw = block.width * k2;
        let loose = !number && !wraps && !t.merged && !a.shrink && side != HAlign::Fill;
        if bw > inside + 0.5 && loose {
            let (need_left, need_right) = match side {
                HAlign::Right => (bw - inside, 0.0),
                HAlign::Center | HAlign::CenterAcross => ((bw - inside) / 2.0, (bw - inside) / 2.0),
                _ => (0.0, bw - inside),
            };
            let free = |c: u32| {
                let at = CellRef::new(t.at.row, c);
                sh.value_ref(at).is_none_or(Value::is_empty) && !merges.iter().any(|m| m.contains(at))
            };
            let mut c = t.at.col;
            while c > 0 && from > left - need_left && free(c - 1) {
                c -= 1;
                from = p.x(c);
            }
            let mut c = if a.h == HAlign::CenterAcross { p.cols.at((f64::from(x1) + p.v.x + 0.5) / p.v.scale).saturating_sub(1) } else { t.at.col };
            while c + 1 < MAX_COLS && to < left + inside + need_right && free(c + 1) {
                c += 1;
                to = p.x(c + 1) - GRID * k;
            }
            over.push((t.at.row, (left - need_left).max(from), (left + inside + need_right).min(to)));
        }
        let wide = match side {
            HAlign::Right => left + inside - bw < from - 0.5,
            HAlign::Center | HAlign::CenterAcross => (inside - bw) / 2.0 + left < from - 0.5 || (inside + bw) / 2.0 + left > to + 0.5,
            _ => left + bw > to + 0.5,
        };
        if wide || y < y0 || y + block.height * k2 > y1 + 0.5 {
            out.push(Draw::Clip { rect: Rect::new(from, y0, (to - from).max(0.0), y1 - y0 - GRID * k), items: draws });
        } else {
            out.append(&mut draws);
        }
    }
}

/// The top of text `tall` high in a cell.
fn upright(v: VAlign, y0: f32, y1: f32, tall: f32, k: f32) -> f32 {
    let inside = y1 - y0 - GRID * k;
    match v {
        VAlign::Top | VAlign::Justify | VAlign::Distributed => y0,
        VAlign::Center => y0 + (inside - tall) / 2.0,
        VAlign::Bottom => y0 + inside - tall,
    }
}

/// The bar and the icon of a cell. Says how far its text moves for the icon.
fn marks(f: &CfLook, style: &Style, [x0, y0, x1, y1]: [f32; 4], k: f32, out: &mut Vec<Draw>) -> Option<f32> {
    if let Some((part, color, fades)) = f.bar {
        let inset = 2.0 * k;
        let (w, h) = ((x1 - x0 - GRID * k - 2.0 * inset).max(0.0) * part.clamp(0.0, 1.0), (y1 - y0 - GRID * k - 2.0 * inset).max(0.0));
        if w > 0.5 && h > 0.5 {
            let (x, y) = (x0 + inset, y0 + inset);
            let segs = vec![PathSeg::Move(x, y), PathSeg::Line(x + w, y), PathSeg::Line(x + w, y + h), PathSeg::Line(x, y + h), PathSeg::Close];
            let paint = if fades {
                let pale = color.map(|c| (f32::from(c) + (255.0 - f32::from(c)) * 0.85) as u8);
                Paint::Linear { p0: (x, y), p1: (x + w, y), stops: vec![(0.0, rgb(color), 1.0), (1.0, rgb(pale), 1.0)] }
            } else {
                Paint::solid(rgb(color))
            };
            out.push(Draw::Path {
                segs,
                fill: Some(paint),
                stroke: fades.then(|| rgb(color)),
                stroke_width: 1.0,
                dash: Vec::new(),
                cap: wordcraft_doc::connector::LineCap::default(),
            });
        }
    }
    let (set, index) = f.icon.as_ref()?;
    let size = (style.font.size * PX).min(16.0) * k;
    let y = upright(style.align.v, y0, y1, size + 2.0 * k, k) + k;
    object::icon(set, *index, x0 + PAD * k, y, size, out);
    Some(size / k + PAD)
}

fn heavier(a: BorderLine, b: BorderLine) -> BorderLine {
    let weight = |l: &BorderLine| match l.style {
        BorderStyle::None => 0,
        BorderStyle::Hair => 1,
        BorderStyle::Dotted => 2,
        BorderStyle::DashDotDot => 3,
        BorderStyle::DashDot => 4,
        BorderStyle::Dashed => 5,
        BorderStyle::Thin => 6,
        BorderStyle::MediumDashDotDot => 7,
        BorderStyle::SlantDashDot | BorderStyle::MediumDashDot => 8,
        BorderStyle::MediumDashed => 9,
        BorderStyle::Medium => 10,
        BorderStyle::Thick => 11,
        BorderStyle::Double => 12,
    };
    if weight(&b) > weight(&a) { b } else { a }
}

/// A border along the far side of cells: `at` is where the next cell starts.
#[allow(clippy::too_many_arguments)]
fn edge(wb: &Workbook, line: BorderLine, from: f32, to: f32, at: f32, down: bool, k: f32, out: &mut Vec<Draw>) {
    let one = k.round().max(1.0);
    let (wide, marks): (f32, &[f32]) = match line.style {
        BorderStyle::None => return,
        BorderStyle::Thin => (1.0, &[]),
        BorderStyle::Hair => (1.0, &[1.0, 1.0]),
        BorderStyle::Dotted => (1.0, &[2.0, 2.0]),
        BorderStyle::Dashed => (1.0, &[3.0, 1.0]),
        BorderStyle::DashDot => (1.0, &[9.0, 3.0, 3.0, 3.0]),
        BorderStyle::DashDotDot => (1.0, &[9.0, 3.0, 3.0, 3.0, 3.0, 3.0]),
        BorderStyle::Medium => (2.0, &[]),
        BorderStyle::MediumDashed => (2.0, &[9.0, 3.0]),
        BorderStyle::MediumDashDot | BorderStyle::SlantDashDot => (2.0, &[9.0, 3.0, 3.0, 3.0]),
        BorderStyle::MediumDashDotDot => (2.0, &[9.0, 3.0, 3.0, 3.0, 3.0, 3.0]),
        BorderStyle::Thick | BorderStyle::Double => (3.0, &[]),
    };
    let color = rgb(rgb_of(line.color, wb).filter(|_| line.color != Color::Auto).unwrap_or([0; 3]));
    // A line stands on the last pixel of the cell before it; a wider one on both sides of that.
    let near = if wide > 1.5 { at - 2.0 * one } else { at - one };
    let mut put = |a: f32, b: f32, n: f32, w: f32| {
        out.push(if down { fill(n, a, w, b - a, color) } else { fill(a, n, b - a, w, color) });
    };
    // It starts a pixel early, where the line that crosses it stands.
    let from = from - one;
    if line.style == BorderStyle::Double {
        put(from, to, near, one);
        put(from, to, near + 2.0 * one, one);
    } else if marks.is_empty() {
        put(from, to, near, wide * one);
    } else {
        // Counted from the corner of the sheet's picture, so that pieces of one line meet.
        let whole: f32 = marks.iter().sum::<f32>() * one;
        let mut a = (from / whole).floor() * whole;
        'all: loop {
            for (i, m) in marks.iter().enumerate() {
                let b = a + m * one;
                if i % 2 == 0 && b > from {
                    put(a.max(from), b.min(to), near, wide * one);
                }
                a = b;
                if a >= to {
                    break 'all;
                }
            }
        }
    }
}
