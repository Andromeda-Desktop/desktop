//! Tables: those with lines drawn around their cells, and those that only have their parts under each other.

use crate::edit::layout::Align;
use crate::office::page::{Area, Para, Piece, Rule, Rules, Shown, Stop, arrange, cross, joined, within};
use std::collections::HashSet;

/// A line beside a cell: how wide, and its colour.
pub type Edge = Option<(f64, u32)>;

#[derive(Clone, Debug)]
pub struct Cell {
    pub row: usize,
    pub column: usize,
    pub down: usize,
    pub across: usize,
    pub fill: Option<u32>,
    /// Top, right, bottom, left.
    pub edges: [Edge; 4],
    pub pieces: Vec<Piece>,
    /// Which way its words run, and its pieces are laid out in what [`Turn::area`] makes of the page.
    pub turn: Turn,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Turn {
    #[default]
    None,
    /// From the bottom to the top.
    Up,
    Down,
}

impl Turn {
    /// A place of the page for a reader who has turned their head.
    #[must_use]
    pub fn point(self, (x, y): (f64, f64)) -> (f64, f64) {
        match self {
            Self::None => (x, y),
            Self::Up => (-y, x),
            Self::Down => (y, -x),
        }
    }

    #[must_use]
    pub fn area(self, a: Area) -> Area {
        let (p, q) = (self.point((a[0], a[1])), self.point((a[2], a[3])));
        [p.0.min(q.0), p.1.min(q.1), p.0.max(q.0), p.1.max(q.1)]
    }

    /// The way back.
    #[must_use]
    pub fn back(self, a: Area) -> Area {
        match self {
            Self::None => a,
            Self::Up => Self::Down.area(a),
            Self::Down => Self::Up.area(a),
        }
    }
}

#[derive(Clone, Debug)]
pub struct Table {
    /// Where its columns and rows begin, and where the last ones end.
    pub xs: Vec<f64>,
    pub ys: Vec<f64>,
    pub cells: Vec<Cell>,
    /// The shapes of the page that it draws.
    pub shapes: Vec<usize>,
    /// Lines are drawn around its cells; else it only puts things side by side.
    pub ruled: bool,
    /// Its rows are rows of one table, and not just what stands beside each other.
    pub data: bool,
}

impl Table {
    #[must_use]
    pub fn area(&self) -> Area {
        [self.xs[0], self.ys[0], self.xs[self.xs.len() - 1], self.ys[self.ys.len() - 1]]
    }

    /// How many of its first rows say what stands under them: they are bold or have a ground, and what follows is not so.
    #[must_use]
    pub fn top_rows(&self) -> usize {
        let rows = self.ys.len() - 1;
        let told = |r: usize| {
            let held: Vec<&Cell> = self.cells.iter().filter(|c| (c.row..c.row + c.down).contains(&r) && !c.pieces.is_empty()).collect();
            let bold = held.iter().all(|c| c.pieces.iter().all(|p| matches!(p, Piece::Para(p) if p.runs.iter().all(|r| r.look.bold || r.text.trim().is_empty()))));
            let ground = held.iter().all(|c| c.fill.is_some());
            (held.len() > 1, bold, ground)
        };
        let first = told(0);
        if !self.data || rows < 3 || !first.0 || !(first.1 || first.2) {
            return 0;
        }
        let like = |r: usize| { let t = told(r); (first.1 && t.1) || (first.2 && t.2) };
        let count = (1..rows).take_while(|&r| like(r)).count() + 1;
        // No cell of theirs goes on below.
        if count > 4 || count == rows || self.cells.iter().any(|c| c.row < count && c.row + c.down > count) { 0 } else { count }
    }

    #[must_use]
    pub fn room(&self, cell: &Cell) -> Area {
        [self.xs[cell.column], self.ys[cell.row], self.xs[cell.column + cell.across], self.ys[cell.row + cell.down]]
    }
}

/// Places that lie within `near` of each other are one.
fn gathered(mut places: Vec<f64>, near: f64) -> Vec<f64> {
    places.sort_by(f64::total_cmp);
    let mut out: Vec<(f64, f64, f64)> = Vec::new(); // sum, count, last
    for p in places {
        match out.last_mut() {
            Some(g) if p - g.2 <= near => *g = (g.0 + p, g.1 + 1.0, p),
            _ => out.push((p, 1.0, p)),
        }
    }
    out.into_iter().map(|g| g.0 / g.1).collect()
}

const TOUCH: f64 = 3.0;

/// How much of the way from `from` to `to` at `at` has a line, and the widest one there that is a line of its own.
fn drawn(rules: &[Rule], at: f64, from: f64, to: f64) -> (f64, Edge) {
    let mut parts: Vec<(f64, f64)> = Vec::new();
    // A line may be drawn in many short pieces.
    let mut seen: Vec<(f64, Edge)> = Vec::new();
    for r in rules.iter().filter(|r| (r.at - at).abs() <= TOUCH && r.to > from && r.from < to) {
        let part = (r.from.max(from), r.to.min(to));
        parts.push(part);
        if !r.edge && r.rgb != 0xff_ffff {
            match seen.iter_mut().find(|s| s.1.is_some_and(|e| (e.0 - r.wide).abs() < 0.1 && e.1 == r.rgb)) {
                Some(s) => s.0 += part.1 - part.0,
                None => seen.push((part.1 - part.0, Some((r.wide, r.rgb)))),
            }
        }
    }
    let edge = seen.into_iter().filter(|s| s.0 > 0.5 * (to - from)).filter_map(|s| s.1).max_by(|a, b| a.0.total_cmp(&b.0));
    parts.sort_by(|a, b| a.0.total_cmp(&b.0));
    let (mut sum, mut end) = (0.0, from);
    for (a, b) in parts {
        if b > end {
            sum += b - a.max(end);
            end = b;
        }
    }
    (sum / (to - from).max(0.1), edge)
}

/// The tables that lines or coloured boxes make. `boxes` are where text stands.
#[must_use]
pub fn ruled(rules: &Rules, boxes: &[Area], pictures: &[Area]) -> Vec<Table> {
    // Lines that touch belong together.
    let all: Vec<(bool, Rule)> = rules.flat.iter().map(|r| (true, *r)).chain(rules.upright.iter().map(|r| (false, *r))).collect();
    if all.len() > 20_000 {
        return Vec::new();
    }
    let area = |(flat, r): &(bool, Rule)| if *flat { [r.from, r.at, r.to, r.at] } else { [r.at, r.from, r.at, r.to] };
    let mut order: Vec<usize> = (0..all.len()).collect();
    order.sort_by(|&a, &b| area(&all[a])[1].total_cmp(&area(&all[b])[1]));
    let mut root: Vec<usize> = (0..all.len()).collect();
    fn top(root: &mut [usize], mut i: usize) -> usize {
        while root[i] != i {
            root[i] = root[root[i]];
            i = root[i];
        }
        i
    }
    let mut open: Vec<usize> = Vec::new();
    for &i in &order {
        let a = area(&all[i]);
        open.retain(|&j| area(&all[j])[3] >= a[1] - TOUCH);
        for &j in &open {
            let b = area(&all[j]);
            if a[0] - TOUCH <= b[2] && b[0] - TOUCH <= a[2] && a[1] - TOUCH <= b[3] && b[1] - TOUCH <= a[3] {
                let (x, y) = (top(&mut root, i), top(&mut root, j));
                root[x] = y;
            }
        }
        open.push(i);
    }
    let mut groups: Vec<(usize, Vec<usize>)> = Vec::new();
    for i in 0..all.len() {
        let r = top(&mut root, i);
        match groups.iter_mut().find(|g| g.0 == r) {
            Some(g) => g.1.push(i),
            None => groups.push((r, vec![i])),
        }
    }
    let made = |held: &[usize], alone: bool| {
        let flat: Vec<Rule> = held.iter().filter(|&&i| all[i].0).map(|&i| all[i].1).collect();
        let upright: Vec<Rule> = held.iter().filter(|&&i| !all[i].0).map(|&i| all[i].1).collect();
        grid(&flat, &upright, &rules.fills, boxes, pictures, alone)
    };
    let mut out: Vec<Table> = groups.iter().filter_map(|(_, held)| made(held, false)).collect();
    // One in another's cell stays only as what the cell holds.
    let areas: Vec<Area> = out.iter().map(Table::area).collect();
    let mut i = 0;
    out.retain(|_| {
        i += 1;
        !areas.iter().enumerate().any(|(j, a)| j != i - 1 && within(&areas[i - 1], a) > 0.6 && (a[2] - a[0]) * (a[3] - a[1]) > 1.05 * (areas[i - 1][2] - areas[i - 1][0]) * (areas[i - 1][3] - areas[i - 1][1]))
    });
    // A box around some words is a table of one cell, which grows with them. One that holds a table stays behind it.
    let single: Vec<Table> = groups.iter().filter_map(|(_, held)| made(held, true)).collect();
    // Every other row of a table on a ground is no box: the rows have the same ends, and parts beside each other.
    let bands: Vec<Area> = single.iter().filter(|t| t.cells.iter().all(|c| c.edges.iter().all(Option::is_none))).map(Table::area).collect();
    let row = |a: &Area| {
        let held: Vec<&Area> = boxes.iter().filter(|b| within(b, a) > 0.5).collect();
        held.iter().any(|p| held.iter().filter(|q| q[1] < p[3] - 1.0 && q[3] > p[1] + 1.0).count() > 2)
    };
    let striped = |a: &Area| bands.iter().filter(|b| (a[0] - b[0]).abs() < 1.0 && (a[2] - b[2]).abs() < 1.0 && row(b)).count() > 2;
    for one in single {
        let a = one.area();
        if striped(&a) {
            continue;
        }
        if !out.iter().any(|t| cross(&t.area(), &a)) {
            out.push(one);
        }
    }
    out
}

fn grid(flat: &[Rule], upright: &[Rule], fills: &[(Area, u32, usize)], boxes: &[Area], pictures: &[Area], alone: bool) -> Option<Table> {
    if flat.is_empty() || upright.is_empty() {
        return None;
    }
    let mut xs = gathered(upright.iter().map(|r| r.at).collect(), TOUCH);
    let mut ys = gathered(flat.iter().map(|r| r.at).collect(), TOUCH);
    // A table that is open at its sides ends where its lines do.
    let (left, right) = flat.iter().fold((f64::MAX, f64::MIN), |n, r| (n.0.min(r.from), n.1.max(r.to)));
    let (above, below) = upright.iter().fold((f64::MAX, f64::MIN), |n, r| (n.0.min(r.from), n.1.max(r.to)));
    if left < xs[0] - 8.0 {
        xs.insert(0, left);
    }
    if right > xs[xs.len() - 1] + 8.0 {
        xs.push(right);
    }
    if above < ys[0] - 8.0 {
        ys.insert(0, above);
    }
    if below > ys[ys.len() - 1] + 8.0 {
        ys.push(below);
    }
    let (columns, rows) = (xs.len() - 1, ys.len() - 1);
    if columns < 1 || rows < 1 || columns > 63 || rows > 400 || (columns * rows < 2) != alone {
        return None;
    }
    let area = [xs[0], ys[0], xs[columns], ys[rows]];
    if pictures.iter().any(|p| within(&area, p) > 0.9) {
        return None;
    }
    // Which cells have a line at their left and top.
    let beside: Vec<Vec<(bool, Edge)>> = (0..rows).map(|r| (0..=columns).map(|c| {
        let d = drawn(upright, xs[c], ys[r], ys[r + 1]);
        (d.0 > 0.55, d.1)
    }).collect()).collect();
    let over: Vec<Vec<(bool, Edge)>> = (0..=rows).map(|r| (0..columns).map(|c| {
        let d = drawn(flat, ys[r], xs[c], xs[c + 1]);
        (d.0 > 0.55, d.1)
    }).collect()).collect();
    let mut held = vec![vec![false; columns]; rows];
    let mut cells: Vec<Cell> = Vec::new();
    for r in 0..rows {
        for c in 0..columns {
            if held[r][c] {
                continue;
            }
            let mut across = 1;
            while c + across < columns && !held[r][c + across] && !beside[r][c + across].0 {
                across += 1;
            }
            let mut down = 1;
            while r + down < rows && (c..c + across).all(|k| !over[r + down][k].0 && !held[r + down][k]) && (c + 1..c + across).all(|k| !beside[r + down][k].0) {
                down += 1;
            }
            for row in held.iter_mut().skip(r).take(down) {
                row[c..c + across].fill(true);
            }
            let widest = |e: Vec<Edge>| -> Edge { e.into_iter().flatten().max_by(|a, b| a.0.total_cmp(&b.0)) };
            let edges = [
                widest((c..c + across).map(|k| over[r][k].1).collect()),
                widest((r..r + down).map(|k| beside[k][c + across].1).collect()),
                widest((c..c + across).map(|k| over[r + down][k].1).collect()),
                widest((r..r + down).map(|k| beside[k][c].1).collect()),
            ];
            cells.push(Cell { row: r, column: c, down, across, fill: None, edges, pieces: Vec::new(), turn: Turn::None });
        }
    }
    let room = |c: &Cell| [xs[c.column], ys[c.row], xs[c.column + c.across], ys[c.row + c.down]];
    // Boxes of a chart or of a plan are no table: words go across their lines, or there are none.
    let mine: Vec<&Area> = boxes.iter().filter(|b| within(b, &area) > 0.5).collect();
    let full = cells.iter().filter(|c| mine.iter().any(|b| within(b, &room(c)) > 0.5)).count();
    let crossed = mine.iter().filter(|b| !cells.iter().any(|c| within(b, &room(c)) > 0.8)).count();
    if alone {
        let whole = boxes.iter().filter(|b| cross(b, &area)).count();
        if mine.is_empty() || mine.len() != whole || crossed > 0 || mine.len() > 12 || pictures.iter().any(|p| cross(p, &area)) {
            return None;
        }
    } else if full < 2 || cells.len() < 2 || crossed * 3 > mine.len() || (columns == 1 && full * 2 < rows) {
        return None;
    }
    let mut shapes: HashSet<usize> = flat.iter().chain(upright).filter(|r| !r.edge).map(|r| r.shape).collect();
    for cell in &mut cells {
        let a = room(cell);
        for (f, rgb, shape) in fills {
            let part = within(&a, f);
            if part > 0.75 {
                cell.fill = Some(*rgb).filter(|c| *c != 0xff_ffff);
                shapes.insert(*shape);
            } else if within(f, &area) > 0.98 && part > 0.02 && (f[2] - f[0]) * (f[3] - f[1]) > 0.75 * (a[2] - a[0]) * (a[3] - a[1]) {
                shapes.insert(*shape);
            }
        }
    }
    Some(Table { xs, ys, cells, shapes: shapes.into_iter().collect(), ruled: true, data: true })
}

/// The cell that a box stands in.
#[must_use]
pub fn cell_of(tables: &[Table], a: &Area) -> Option<(usize, usize)> {
    let (x, y) = (f64::midpoint(a[0], a[2]), f64::midpoint(a[1], a[3]));
    let t = tables.iter().position(|t| {
        let b = t.area();
        x > b[0] && x < b[2] && y > b[1] - 1.0 && y < b[3] + 1.0
    })?;
    let table = &tables[t];
    let most = table.cells.iter().enumerate().map(|(i, c)| (i, within(a, &table.room(c)))).max_by(|p, q| p.1.total_cmp(&q.1))?;
    (most.1 > 0.0).then_some((t, most.0))
}

/// Words beside a table's lines that name its rows are its first column, or its last one.
pub fn named(table: &mut Table, free: &mut Vec<Para>) {
    for left in [true, false] {
        let a = table.area();
        let rows = table.ys.len() - 1;
        let (at, rest): (Vec<Para>, Vec<Para>) = std::mem::take(free).into_iter().partition(|p| {
            let b = p.area();
            let mid = f64::midpoint(b[1], b[3]);
            mid > a[1] && mid < a[3] && if left { b[2] < a[0] + 2.0 } else { b[0] > a[2] - 2.0 }
        });
        *free = rest;
        let row = |p: &Para| {
            let b = p.area();
            (0..rows).find(|&r| (b[3].min(table.ys[r + 1]) - b[1].max(table.ys[r])) > 0.6 * (b[3] - b[1])).filter(|_| p.lines.len() == 1)
        };
        let mut rows_of: Vec<Option<usize>> = at.iter().map(row).collect();
        let near = at.iter().map(|p| if left { a[0] - p.area()[2] } else { p.area()[0] - a[2] }).fold(f64::MAX, f64::min) < 40.0;
        // Running text is no name.
        let words = at.iter().map(|p| p.runs.iter().map(|r| r.text.split_whitespace().count()).sum::<usize>()).sum::<usize>();
        let fits = near && words <= 5 * at.len() && at.len() >= 3 && at.len() * 3 >= rows && rows_of.iter().all(Option::is_some) && {
            rows_of.sort_unstable();
            rows_of.windows(2).all(|w| w[0] != w[1])
        };
        if !fits {
            free.extend(at);
            continue;
        }
        let mut names: Vec<Option<Para>> = (0..rows).map(|_| None).collect();
        for p in at {
            if let Some(r) = row(&p) { names[r] = Some(p); }
        }
        let edge = names.iter().flatten().map(Para::area).fold(if left { f64::MAX } else { f64::MIN }, |n, b| if left { n.min(b[0]) } else { n.max(b[2]) });
        let column = if left {
            table.xs.insert(0, edge - 1.0);
            table.cells.iter_mut().for_each(|c| c.column += 1);
            0
        } else {
            table.xs.push(edge + 1.0);
            table.xs.len() - 2
        };
        table.cells.extend(names.into_iter().enumerate().map(|(row, p)| Cell {
            row, column, down: 1, across: 1, fill: None, edges: [None; 4], pieces: p.into_iter().map(Piece::Para).collect(), turn: Turn::None,
        }));
        table.cells.sort_by_key(|c| (c.row, c.column));
    }
}

/// What stands side by side, row after row, as pieces that follow each other.
pub fn rows(groups: Vec<Vec<Piece>>, pictures: &[Shown]) -> Vec<Piece> {
    if groups.is_empty() {
        return Vec::new();
    }
    if groups.len() == 1 {
        let group = groups.into_iter().next().unwrap_or_default();
        return vec![side_by_side(group, pictures)];
    }
    // Rows whose parts do not stand under each other are not one table.
    match aligned(&groups, pictures) {
        Some(table) => vec![Piece::Table(table)],
        None if groups.len() == 2 => groups.into_iter().map(|g| side_by_side(g, pictures)).collect(),
        None => {
            // The longest run from the top that is one, and then the rest.
            let (mut n, mut last) = (1, 2);
            while last < groups.len() && last < n + 4 {
                if aligned(&groups[..last], pictures).is_some() {
                    n = last;
                }
                last += 1;
            }
            let mut groups = groups;
            let rest = groups.split_off(n);
            let mut out = rows(groups, pictures);
            out.extend(rows(rest, pictures));
            out
        }
    }
}

/// The strips that no more than a few of the rows go across.
pub fn strips(rows: &[Vec<Area>], few: usize) -> Vec<(f64, f64)> {
    let mut events: Vec<(f64, i32)> = rows.iter().flat_map(|r| {
        // What touches in a row counts once.
        let mut r = r.clone();
        r.sort_by(|a, b| a[0].total_cmp(&b[0]));
        let mut merged: Vec<(f64, f64)> = Vec::new();
        for a in r {
            match merged.last_mut() {
                Some(m) if a[0] < m.1 + 0.5 => m.1 = m.1.max(a[2]),
                _ => merged.push((a[0], a[2])),
            }
        }
        merged.into_iter().flat_map(|(a, b)| [(a, 1), (b, -1)]).collect::<Vec<_>>()
    }).collect();
    events.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
    let few = i32::try_from(few).unwrap_or(0);
    let mut out = Vec::new();
    let (mut count, mut since) = (0, None);
    for (x, d) in events {
        let was = count;
        count += d;
        if was > few && count <= few {
            since = Some(x);
        } else if was <= few && count > few
            && let Some(from) = since.take()
            && x - from >= 2.5
        {
            out.push((from, x));
        }
    }
    out
}

fn aligned(groups: &[Vec<Piece>], pictures: &[Shown]) -> Option<Table> {
    let areas: Vec<Vec<Area>> = groups.iter().map(|g| g.iter().map(|p| p.area(pictures)).collect()).collect();
    let count = groups.iter().filter(|g| g.len() > 1).count();
    let strips = strips(&areas, count / 8);
    if strips.is_empty() || strips.len() > 62 {
        return None;
    }
    // Most rows have a part in most of the columns, or the first and one more.
    let whole = areas.iter().flatten().copied().reduce(joined)?;
    let mut xs = vec![whole[0]];
    // A column begins where its parts do when they start under each other.
    for (from, to) in &strips {
        let ends: Vec<f64> = areas.iter().flatten().filter(|a| a[0] > to - 0.1 && a[0] < to + 40.0).map(|a| a[2]).collect();
        let even = ends.len() > 2 && ends.iter().all(|e| (e - ends[0]).abs() < 1.5);
        // Figures that end under each other may come out wider on their left.
        let best = if to - from > 8.0 { (to - if even { 14.0 } else { 4.0 }).max(f64::midpoint(*from, *to)) } else { f64::midpoint(*from, *to) };
        // Where the fewest parts lie across it, and nearest to there.
        let crossed = |x: f64| areas.iter().flatten().filter(|a| a[0] < x - 0.2 && a[2] > x + 0.2).count();
        let steps = ((to - from) / 0.5) as usize;
        let at = (0..=steps).map(|i| from + 0.5 * i as f64).chain([best]).min_by(|a, b| crossed(*a).cmp(&crossed(*b)).then((a - best).abs().total_cmp(&(b - best).abs())));
        xs.push(at.unwrap_or(best));
    }
    xs.push(whole[2]);
    let place = |a: &Area| {
        let inner = &xs[1..xs.len() - 1];
        let first = inner.iter().filter(|x| **x <= a[0] + 0.6).count();
        let last = inner.iter().filter(|x| **x < a[2] - 0.6).count();
        (first, last.max(first))
    };
    let two = areas.iter().filter(|r| {
        let mut held: Vec<usize> = r.iter().map(|a| place(a).0).collect();
        held.dedup();
        held.len() > 1
    }).count();
    if two * 2 < groups.len() {
        return None;
    }
    let mut ys = vec![whole[1]];
    for w in areas.windows(2) {
        let low = w[0].iter().fold(f64::MIN, |n, a| n.max(a[3]));
        let high = w[1].iter().fold(f64::MAX, |n, a| n.min(a[1]));
        ys.push(f64::midpoint(low, high).max(ys[ys.len() - 1] + 0.5));
    }
    ys.push(whole[3]);
    let columns = xs.len() - 1;
    let mut cells: Vec<Cell> = Vec::new();
    for (r, group) in groups.iter().enumerate() {
        // What goes over several columns takes all that it touches with it.
        let mut spans: Vec<(usize, usize, Vec<Piece>)> = Vec::new();
        let mut parts: Vec<(usize, usize, Piece)> = group.iter().zip(&areas[r]).map(|(p, a)| {
            let (first, last) = place(a);
            (first, last, p.clone())
        }).collect();
        parts.sort_by_key(|p| (p.0, p.1));
        for (first, last, p) in parts {
            match spans.last_mut() {
                Some(s) if first <= s.1 => {
                    s.1 = s.1.max(last);
                    s.2.push(p);
                }
                _ => spans.push((first, last, vec![p])),
            }
        }
        let mut c = 0;
        let empty = |c: usize| Cell { row: r, column: c, down: 1, across: 1, fill: None, edges: [None; 4], pieces: Vec::new(), turn: Turn::None };
        for (first, last, held) in spans {
            cells.extend((c..first).map(empty));
            cells.push(Cell { across: last + 1 - first, pieces: arrange(held, pictures), ..empty(first) });
            c = last + 1;
        }
        cells.extend((c..columns).map(empty));
    }
    let data = groups.len() > 2 || columns > 2;
    Some(Table { xs, ys, cells, shapes: Vec::new(), ruled: false, data })
}

/// One row of parts: with tabs between them when each is one line, or a table without lines.
pub fn side_by_side(mut group: Vec<Piece>, pictures: &[Shown]) -> Piece {
    let area = |p: &Piece| p.area(pictures);
    group.sort_by(|a, b| area(a)[0].total_cmp(&area(b)[0]));
    let base = |p: &Piece| match p {
        Piece::Para(p) if p.lines.len() == 1 && p.sign.is_none() && !p.back => Some(p.lines[0].2),
        _ => None,
    };
    let first = group.first().and_then(base);
    let level = first.is_some_and(|y| group.iter().all(|p| base(p).is_some_and(|b| (b - y).abs() < 1.5)));
    let apart = group.windows(2).all(|w| area(&w[1])[0] >= area(&w[0])[2] - 0.5);
    if level && apart {
        return Piece::Para(tabbed(group));
    }
    let areas: Vec<Vec<Area>> = vec![group.iter().map(area).collect()];
    if strips(&areas, 0).is_empty() {
        // They lie over each other: the only thing left is one after the other, as they are read.
        let whole = areas[0].iter().copied().reduce(joined).unwrap_or_default();
        group.sort_by(|a, b| area(a)[1].total_cmp(&area(b)[1]));
        let cell = Cell { row: 0, column: 0, down: 1, across: 1, fill: None, edges: [None; 4], pieces: group, turn: Turn::None };
        return Piece::Table(Table { xs: vec![whole[0], whole[2]], ys: vec![whole[1], whole[3]], cells: vec![cell], shapes: Vec::new(), ruled: false, data: false });
    }
    match aligned(&[group.clone()], pictures) {
        Some(mut table) => {
            table.data = false;
            Piece::Table(table)
        }
        None => {
            let whole = areas[0].iter().copied().reduce(joined).unwrap_or_default();
            let cell = Cell { row: 0, column: 0, down: 1, across: 1, fill: None, edges: [None; 4], pieces: group, turn: Turn::None };
            Piece::Table(Table { xs: vec![whole[0], whole[2]], ys: vec![whole[1], whole[3]], cells: vec![cell], shapes: Vec::new(), ruled: false, data: false })
        }
    }
}

/// Only dots.
#[must_use]
pub fn dotted(p: &Piece) -> bool {
    let Piece::Para(p) = p else { return false };
    let text = p.text();
    p.lines.len() == 1 && text.chars().filter(|c| matches!(c, '.' | '\u{2026}')).map(|c| if c == '.' { 1 } else { 3 }).sum::<usize>() > 3 && text.chars().all(|c| matches!(c, '.' | '\u{2026}' | ' ' | '\t'))
}

/// Parts of a line as one paragraph with tab stops.
fn tabbed(group: Vec<Piece>) -> Para {
    let mut parts = group.into_iter().filter_map(|p| if let Piece::Para(p) = p { Some(p) } else { None });
    let mut out = parts.next().unwrap_or_else(|| unreachable!("a row has parts"));
    out.align = Align::Left;
    out.breaks.clear();
    let mut end = out.lines[0].1;
    let mut dots = false;
    for p in parts {
        let (x0, x1, _) = p.lines[0];
        if dotted(&Piece::Para(p.clone())) {
            dots = true;
            continue;
        }
        // What ends at the column's edge and starts far from what is before it ends at its stop.
        let ends = dots || x0 - end > 40.0 && p.align == Align::Right;
        out.stops.push(Stop { at: if ends { x1 } else { x0 }, ends, dots: std::mem::take(&mut dots) });
        if let Some(last) = out.runs.last_mut() {
            last.text.push('\t');
        }
        let count: usize = out.runs.iter().map(|r| r.text.chars().count()).sum();
        out.runs.extend(p.runs);
        out.spots.extend(p.spots.iter().map(|s| (s.0 + count, s.1, s.2)));
        end = x1;
        out.lines[0].1 = x1;
        out.x1 = out.x1.max(p.x1);
        out.size = out.size.max(p.size);
    }
    out
}

/// Gives the lines that stand in a cell the alignment that their column shows: in the file each has only its place.
pub fn align(table: &mut Table) {
    let columns = table.xs.len() - 1;
    let line = |c: &Cell| -> Option<(f64, f64)> {
        match c.pieces.as_slice() {
            _ if c.turn != Turn::None => None,
            [Piece::Para(p)] if p.lines.len() == 1 && p.stops.is_empty() && p.sign.is_none() => Some((p.lines[0].0, p.lines[0].1)),
            _ => None,
        }
    };
    let spread = |v: &[f64]| -> f64 {
        // Without the one that stands out most, when there are many.
        let mut v = v.to_vec();
        v.sort_by(f64::total_cmp);
        let cut = v.len() / 8;
        v[v.len() - 1 - cut] - v[cut]
    };
    let mut told: Vec<Option<Align>> = Vec::new();
    for c in 0..columns {
        let held: Vec<(f64, f64)> = table.cells.iter().filter(|cell| cell.column == c && cell.across == 1).filter_map(line).collect();
        if held.len() < 2 {
            told.push(None);
            continue;
        }
        let left = spread(&held.iter().map(|h| h.0).collect::<Vec<_>>());
        let right = spread(&held.iter().map(|h| h.1).collect::<Vec<_>>());
        let mid = spread(&held.iter().map(|h| f64::midpoint(h.0, h.1)).collect::<Vec<_>>());
        // All as wide as each other: where they stand between the lines tells it.
        told.push(if table.ruled && left < 1.5 && right < 1.5 { None } else if left < 1.5 { Some(Align::Left) } else if right < 2.0 && right < mid { Some(Align::Right) } else if mid < 2.5 { Some(Align::Center) } else if right < 0.5 * left && right < mid { Some(Align::Right) } else { None });
    }
    let xs = table.xs.clone();
    for cell in &mut table.cells {
        let Some((x0, x1)) = line(cell) else { continue };
        let (left, right) = (x0 - xs[cell.column], xs[cell.column + cell.across] - x1);
        let own = if table.ruled && (left - right).abs() < 2.5 && left > 5.0 {
            Align::Center
        } else if table.ruled && right < 8.0 && left > 3.0 * right + 8.0 {
            Align::Right
        } else {
            Align::Left
        };
        let [Piece::Para(p)] = cell.pieces.as_mut_slice() else { continue };
        p.align = if cell.across == 1 { told[cell.column].unwrap_or(own) } else { own };
        (p.x0, p.x1, p.first) = match p.align {
            Align::Right => (x0.min(xs[cell.column]).max(xs[cell.column]), x1, x0),
            Align::Center => {
                // As much room on both sides as there is.
                let half = (f64::midpoint(x0, x1) - xs[cell.column]).min(xs[cell.column + cell.across] - f64::midpoint(x0, x1)).max((x1 - x0) / 2.0);
                (f64::midpoint(x0, x1) - half, f64::midpoint(x0, x1) + half, x0)
            }
            _ => (x0, xs[cell.column + cell.across], x0),
        };
    }
}

/// Lines and coloured boxes behind a table without lines of its own become the edges and grounds of its cells.
pub fn dressed(table: &mut Table, rules: &Rules, used: &mut HashSet<usize>) {
    let a = table.area();
    let around = [a[0] - 12.0, a[1] - 8.0, a[2] + 12.0, a[3] + 8.0];
    for r in rules.flat.iter().filter(|r| !r.edge && r.rgb != 0xff_ffff && r.from > around[0] && r.to < around[2] && r.at > around[1] && r.at < around[3]) {
        if used.contains(&r.shape) {
            continue;
        }
        let Some(at) = (0..table.ys.len()).min_by(|&i, &j| (table.ys[i] - r.at).abs().total_cmp(&(table.ys[j] - r.at).abs())) else { continue };
        if (table.ys[at] - r.at).abs() > 9.0 {
            continue;
        }
        let mut hit = false;
        for c in &mut table.cells {
            let (x0, x1) = (table.xs[c.column], table.xs[c.column + c.across]);
            let part = (r.to.min(x1) - r.from.max(x0)) / (x1 - x0).max(0.1);
            if part > 0.4 {
                if c.row == at {
                    c.edges[0] = Some((r.wide, r.rgb));
                    hit = true;
                } else if c.row + c.down == at {
                    c.edges[2] = Some((r.wide, r.rgb));
                    hit = true;
                }
            }
        }
        if hit {
            // The border goes where the line was, when no words are in the way.
            if at == 0 {
                table.ys[0] = table.ys[0].min(r.at);
            } else if at + 1 == table.ys.len() {
                table.ys[at] = table.ys[at].max(r.at);
            } else if r.at > table.ys[at - 1] && r.at < table.ys[at + 1] {
                table.ys[at] = r.at;
            }
            used.insert(r.shape);
        }
    }
    for (f, rgb, shape) in &rules.fills {
        // What is much larger than the table lies behind it.
        if !cross(f, &a) || used.contains(shape) || f[3] - f[1] >= 1.6 * (a[3] - a[1]) {
            continue;
        }
        let mut hit = false;
        for c in &mut table.cells {
            let room = [table.xs[c.column], table.ys[c.row], table.xs[c.column + c.across], table.ys[c.row + c.down]];
            if within(&room, f) > 0.6 {
                c.fill = Some(*rgb).filter(|c| *c != 0xff_ffff);
                hit = true;
            }
        }
        if hit && *rgb != 0xff_ffff {
            used.insert(*shape);
        }
    }
}
