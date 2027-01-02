//! Column widths of a table from the widths its cells ask for, where the saved grid isn't what
//! Word would lay out: every rule here was measured in Word, in tables whose grid and cells differ.

use std::ops::Range;

use wordcraft_doc::{Table, table::Cell};

use crate::table::{UNBOUNDED, grid_cols};

/// How far a saved grid may be from a table's width and still be Word's own result for it.
const GRID_FITS: f32 = 0.5;
/// The narrowest a fixed table's columns get when the ones before them fill the table.
const FIXED_MIN_COLUMN: f32 = 12.0;

/// What the cells of a table need: each column's narrowest and widest content, cell margins
/// included, from the cells that stand in it alone, and the same of every merged cell.
#[derive(Default)]
pub(crate) struct Needs {
    pub cols: Vec<(f32, f32)>,
    pub merged: Vec<(usize, usize, (f32, f32))>,
    /// Columns that a cell stands in alone.
    pub own: Vec<bool>,
}

/// What a cell asks for.
#[derive(Clone, Copy, PartialEq)]
enum Ask {
    Nothing,
    Points(f32),
    /// A share of the table's width, of 1.
    Share(f32),
}

fn ask(cell: &Cell) -> Ask {
    let sane = |w: &f32| w.is_finite() && *w > 0.0;
    match (cell.props.width_pct.filter(sane), cell.props.width.filter(sane)) {
        (Some(p), _) => Ask::Share((p / 100.0).min(10.0)),
        (_, Some(w)) if w < UNBOUNDED => Ask::Points(w),
        _ => Ask::Nothing,
    }
}

/// Every cell of the table with its columns, clipped to the grid's `n`.
fn cells(t: &Table, n: usize) -> impl Iterator<Item = (Range<usize>, &Cell)> {
    t.rows
        .iter()
        .flat_map(move |row| {
            row.cells.iter().scan(row.first_grid(), move |g, cell| {
                let from = *g;
                *g = g.saturating_add(cell.span());
                Some((from..(*g).min(n), cell))
            })
        })
        .filter(|(cols, _)| !cols.is_empty())
}

fn sum(widths: &[f32], cols: &Range<usize>) -> f32 {
    widths.get(cols.clone()).map_or(0.0, |w| w.iter().sum())
}

/// A merged cell whose other columns are known gives the last unknown one what is left of it.
fn settle_merged(columns: &mut [Option<f32>], merged: &[(Range<usize>, f32)]) {
    loop {
        let next = merged.iter().find_map(|(cols, width)| {
            let cs = columns.get(cols.clone())?;
            let mut unknown = cols.clone().zip(cs).filter(|(_, c)| c.is_none());
            let (col, _) = unknown.next().filter(|_| unknown.next().is_none())?;
            Some((col, (width - cs.iter().flatten().sum::<f32>()).max(0.0)))
        });
        let Some((col, w)) = next else { return };
        let Some(slot) = columns.get_mut(col) else { return };
        *slot = Some(w);
    }
}

/// A merged cell wider than its columns widens the last of them, in reading order.
fn widen_to_merged(columns: &mut [Option<f32>], merged: &[(Range<usize>, f32)], rtl: bool) {
    for (cols, width) in merged {
        let Some(cs) = columns.get_mut(cols.clone()) else { continue };
        let more = width - cs.iter().flatten().sum::<f32>();
        if more > 0.0
            && let Some(last) = if rtl { cs.first_mut() } else { cs.last_mut() }
        {
            *last = Some(last.unwrap_or(0.0) + more);
        }
    }
}

/// Columns too wide together give up width in proportion to their room above `least`.
fn squeeze(widths: &mut [f32], least: &[f32], target: f32) {
    let total: f32 = widths.iter().sum();
    let over = total - target;
    if over <= 0.0 || total <= 0.0 {
        return;
    }
    let room: f32 = widths.iter().zip(least).map(|(w, m)| (w - m).max(0.0)).sum();
    if room >= over {
        for (w, m) in widths.iter_mut().zip(least) {
            *w -= (*w - m).max(0.0) * over / room;
        }
    } else {
        widths.iter_mut().for_each(|w| *w *= target / total);
    }
}

/// Takes `over` off the columns above their least width, as much from each.
fn take_equally(widths: &mut [f32], least: &[f32], mut over: f32) {
    for _ in 0..=widths.len() {
        let rich = widths.iter().zip(least).filter(|(w, m)| **w > **m + 0.001).count();
        if over <= 0.01 || rich == 0 {
            return;
        }
        let share = over / rich as f32;
        for (w, m) in widths.iter_mut().zip(least) {
            let taken = share.min((*w - m).max(0.0));
            *w -= taken;
            over -= taken;
        }
    }
}

/// Each column's widest content with the merged cells' too: a merged cell shares what its columns
/// lack in proportion to what they hold, an empty one getting nothing (by the grid when all are).
pub(crate) fn natural(needs: &Needs, grid: &[f32]) -> Vec<f32> {
    let mut out: Vec<f32> = needs.cols.iter().map(|c| c.1.max(c.0)).collect();
    for &(g, span, (_, hi)) in &needs.merged {
        let cols = g..g.saturating_add(span).min(out.len());
        let have = sum(&out, &cols);
        if hi <= have {
            continue;
        }
        let weights: Vec<f32> = if have > 0.0 { out.get(cols.clone()) } else { grid.get(cols.clone()) }.unwrap_or_default().to_vec();
        let total: f32 = weights.iter().sum();
        let n = cols.len().max(1) as f32;
        for (i, c) in out.iter_mut().skip(cols.start).take(cols.len()).enumerate() {
            let w = weights.get(i).copied().unwrap_or(0.0);
            *c += (hi - have) * if total > 0.0 { w / total } else { 1.0 / n };
        }
    }
    out
}

/// Whether the saved grid is as wide as the table asks to be: then it holds what Word made of the
/// cells, and our measure of the text would only move it.
pub(crate) fn grid_fits(t: &Table, target: f32) -> bool {
    t.grid.len() == grid_cols(t) && (t.grid.iter().sum::<f32>() - target).abs() <= GRID_FITS
}

/// Whether no cell asks for a width.
pub(crate) fn unsized_cells(t: &Table) -> bool {
    t.rows.iter().flat_map(|r| &r.cells).all(|c| ask(c) == Ask::Nothing)
}

/// The columns of an autofit table `target` wide: a column is as wide as its widest cell asks
/// (percentages are of the table), at least its longest word, or its content on one line where no
/// cell asks. Too wide together they are squeezed; too narrow, the columns no cell sizes share
/// what is left in proportion to their content, else all do in proportion to their widths.
/// Percentages stop at 100% from the first column on, and what a column lacks to its longest word
/// the others then give up in equal parts. `None` when a column only merged cells cover stays open.
pub(crate) fn within(t: &Table, needs: &Needs, target: f32) -> Option<Vec<f32>> {
    let n = needs.cols.len();
    if n == 0 || !target.is_finite() || target <= 0.0 {
        return None;
    }
    let (mut points, mut shares) = (vec![None; n], vec![None; n]);
    let (mut merged_points, mut merged_shares) = (Vec::new(), Vec::new());
    for (cols, cell) in cells(t, n) {
        let (columns, merged, w) = match ask(cell) {
            Ask::Nothing => continue,
            Ask::Points(w) => (&mut points, &mut merged_points, w),
            Ask::Share(p) => (&mut shares, &mut merged_shares, p),
        };
        if cell.span() > 1 {
            merged.push((cols, w));
        } else if let Some(c) = columns.get_mut(cols.start) {
            *c = Some(f32::max(c.unwrap_or(0.0), w));
        }
    }
    for (columns, merged) in [(&mut shares, &merged_shares), (&mut points, &merged_points)] {
        settle_merged(columns, merged);
        let known: Vec<_> = merged.iter().filter(|(cols, _)| columns.get(cols.clone()).is_some_and(|c| c.iter().all(Option::is_some))).cloned().collect();
        widen_to_merged(columns, &known, t.props.bidi_visual);
    }
    let unsized_col: Vec<bool> = shares.iter().zip(&points).map(|(p, w)| p.is_none() && w.is_none()).collect();
    if !unsized_cells(t) && unsized_col.iter().zip(&needs.own).any(|(u, own)| *u && !own) {
        return None;
    }
    // Percentages of every column that come short of 100% are scaled up to it.
    let all: f32 = shares.iter().flatten().sum();
    if all > 0.0 && all < 1.0 && shares.iter().all(Option::is_some) {
        shares.iter_mut().flatten().for_each(|p| *p /= all);
    }
    let mut left = 1.0f32;
    for p in shares.iter_mut().flatten() {
        *p = f32::min(*p, left);
        left -= *p;
    }
    let mut least: Vec<f32> = needs.cols.iter().map(|c| c.0).collect();
    // A merged cell's longest word is its columns' too, in proportion to what they ask, with each
    // one's own longest word added where that is in points.
    let stated: Vec<f32> = (0..n)
        .map(|i| match shares.get(i).copied().flatten() {
            Some(p) => p * target,
            None => {
                let own = needs.cols.get(i).map_or(0.0, |c| c.1);
                f32::max(points.get(i).copied().flatten().unwrap_or(own), least.get(i).copied().unwrap_or(0.0))
            }
        })
        .collect();
    let weights: Vec<f32> = stated.iter().zip(&shares).zip(&least).map(|((s, p), m)| s + if p.is_some() { 0.0 } else { *m }).collect();
    for &(g, span, (need, _)) in &needs.merged {
        let cols = g..g.saturating_add(span).min(n);
        let weight = sum(&weights, &cols);
        if weight <= 0.0 || need <= sum(&least, &cols) {
            continue;
        }
        // Columns that ask for enough together stay within that.
        let fits = sum(&stated, &cols) >= need;
        let (Some(s), Some(w)) = (stated.get(cols.clone()), weights.get(cols.clone())) else { continue };
        let Some(m) = least.get_mut(cols) else { continue };
        for ((m, s), w) in m.iter_mut().zip(s).zip(w) {
            let share = need * w / weight;
            *m = m.max(if fits { share.min(*s) } else { share });
        }
        let short = need - m.iter().sum::<f32>();
        let rooms: Vec<f32> = s.iter().zip(m.iter()).map(|(s, m)| (s - m).max(0.0)).collect();
        let room: f32 = rooms.iter().sum();
        if fits && short > 0.0 && room > 0.0 {
            m.iter_mut().zip(rooms).for_each(|(m, r)| *m += short * r / room);
        }
    }
    let least_total: f32 = least.iter().sum();
    let target = if least_total > target {
        if grid_fits(t, least_total) {
            return Some(t.grid.clone());
        }
        least_total
    } else {
        target
    };
    let natural = natural(needs, &t.grid);
    let mut widths: Vec<f32> = (0..n)
        .map(|i| {
            let at = |v: &[f32]| v.get(i).copied().unwrap_or(0.0);
            let asked = match (shares.get(i).copied().flatten(), points.get(i).copied().flatten()) {
                (None, None) => at(&natural),
                (p, w) => f32::max(p.map_or(0.0, |p| p * target), w.unwrap_or(0.0)),
            };
            asked.max(at(&least))
        })
        .collect();
    let total: f32 = widths.iter().sum();
    if total > target && shares.iter().all(Option::is_some) {
        take_equally(&mut widths, &least, total - target);
    } else if total > target {
        squeeze(&mut widths, &least, target);
    } else {
        let any = unsized_col.iter().any(|u| *u);
        let grows = |i: usize| !any || unsized_col.get(i).copied().unwrap_or(false);
        let grown: f32 = widths.iter().enumerate().filter(|(i, _)| grows(*i)).map(|(_, w)| *w).sum();
        if grown <= 0.0 {
            return None;
        }
        let k = (target - total + grown) / grown;
        widths.iter_mut().enumerate().filter(|(i, _)| grows(*i)).for_each(|(_, w)| *w *= k);
    }
    widths.iter().all(|w| w.is_finite() && *w >= 0.0).then_some(widths)
}

/// The columns of an autofit table of no width of its own whose cells all ask in points: each as
/// wide as its widest cell, the table as wide as they come to, whatever the saved grid. A column
/// some row leaves empty is at least its grid's; one only merged cells cover starts at nothing. A
/// merged cell wider than its columns widens the last of them, and its longest word widens them
/// together. Cells too wide for `avail` are squeezed. `None` where the grid says the same.
pub(crate) fn automatic(t: &Table, needs: &Needs, avail: f32, nested: bool) -> Option<Vec<f32>> {
    let n = needs.cols.len();
    if n == 0 || t.grid.len() != n || cells(t, n).any(|(_, c)| !matches!(ask(c), Ask::Points(_))) {
        return None;
    }
    let mut widths: Vec<Option<f32>> = vec![None; n];
    let mut merged = Vec::new();
    for (cols, cell) in cells(t, n) {
        let Ask::Points(w) = ask(cell) else { continue };
        if cell.span() > 1 {
            merged.push((cols, w));
        } else if let Some(c) = widths.get_mut(cols.start) {
            *c = Some(f32::max(c.unwrap_or(0.0), w));
        }
    }
    for row in &t.rows {
        let end = row.cells.iter().fold(row.first_grid(), |g, c| g.saturating_add(c.span()));
        for (i, (c, g)) in widths.iter_mut().zip(&t.grid).enumerate() {
            if i < row.first_grid() || i >= end {
                *c = Some(f32::max(c.unwrap_or(0.0), *g));
            }
        }
    }
    settle_merged(&mut widths, &merged);
    widen_to_merged(&mut widths, &merged, t.props.bidi_visual);
    let mut widths: Vec<f32> = widths.into_iter().map(|w| w.unwrap_or(0.0)).collect();
    let total: f32 = widths.iter().sum();
    if !total.is_finite() || total <= 0.0 {
        return None;
    }
    let stale = widths.iter().zip(&t.grid).any(|(w, g)| (w - g).abs() > GRID_FITS);
    let over = |widths: &[f32]| widths.iter().sum::<f32>() > avail + GRID_FITS;
    if !stale && !nested && !over(&widths) {
        return None;
    }
    for (w, c) in widths.iter_mut().zip(&needs.cols) {
        *w = w.max(c.0);
    }
    for &(g, span, (need, _)) in &needs.merged {
        let cols = g..g.saturating_add(span).min(n);
        if need <= sum(&widths, &cols) {
            continue;
        }
        let (Some(ws), Some(cs)) = (widths.get_mut(cols.clone()), needs.cols.get(cols)) else { continue };
        let weight: f32 = ws.iter().zip(cs).map(|(w, c)| w + c.0).sum();
        let count = ws.len().max(1) as f32;
        for (w, c) in ws.iter_mut().zip(cs) {
            *w = w.max(if weight > 0.0 { need * (*w + c.0) / weight } else { need / count });
        }
    }
    if over(&widths) {
        let least: Vec<f32> = needs.cols.iter().map(|c| c.0).collect();
        squeeze(&mut widths, &least, avail);
    }
    Some(widths)
}

/// A fixed table's columns: the widest width its cells ask for, the grid's where none does. In a
/// table with a width of its own (`target`) percentages take their share of it and the others
/// share the rest in proportion; when they overrun it the columns are starved from the last one
/// on, down to 12 pt each. `pad` is a cell's side margins together.
pub(crate) fn fixed(t: &Table, grid: &[f32], target: Option<f32>, pad: f32) -> Option<Vec<f32>> {
    let n = grid.len();
    let (mut points, mut shares) = (vec![0.0f32; n], vec![None::<f32>; n]);
    let mut used = 0;
    let mut any = false;
    for (cols, cell) in cells(t, n) {
        used = used.max(cols.end);
        let what = ask(cell);
        any |= what != Ask::Nothing;
        if cell.span() > 1 {
            continue;
        }
        match what {
            Ask::Nothing => {}
            Ask::Points(w) => points.iter_mut().skip(cols.start).take(1).for_each(|c| *c = c.max(w)),
            Ask::Share(p) => shares.iter_mut().skip(cols.start).take(1).for_each(|c| *c = Some(f32::max(c.unwrap_or(0.0), p))),
        }
    }
    // Percentages alone are settled with the grid's width.
    if !any || shares.iter().all(Option::is_some) {
        return None;
    }
    for ((w, p), g) in points.iter_mut().zip(&shares).zip(grid) {
        if *w <= 0.0 && (target.is_some() && p.is_none() || target.is_none()) || target.is_none() && p.is_some() {
            *w = g.max(0.0);
        }
    }
    let Some(target) = target else { return Some(points) };
    let mut widths = vec![0.0f32; n];
    for starved in 0..=used {
        let live = used - starved;
        let base = target - FIXED_MIN_COLUMN * starved as f32;
        let share: f32 = shares.iter().take(live).flatten().sum();
        let rest: Vec<usize> = shares.iter().take(live).enumerate().filter(|(_, p)| p.is_none()).map(|(i, _)| i).collect();
        if live != 0 && share != 0.0 && share * base + rest.len() as f32 * FIXED_MIN_COLUMN > base + 0.01 {
            continue;
        }
        for (w, p) in widths.iter_mut().zip(&shares).take(live) {
            *w = p.map_or(0.0, |p| p * base);
        }
        let room = (base - share * base).max(0.0);
        let mut shared: Vec<f32> = rest.iter().filter_map(|i| points.get(*i).copied()).collect();
        let wanted: f32 = shared.iter().sum();
        if wanted > room {
            let least = vec![pad; shared.len()];
            squeeze(&mut shared, &least, room);
        } else if wanted > 0.0 {
            shared.iter_mut().for_each(|w| *w *= room / wanted);
        }
        for (i, w) in rest.iter().zip(shared) {
            widths.iter_mut().skip(*i).take(1).for_each(|c| *c = w);
        }
        widths.iter_mut().take(used).skip(live).for_each(|w| *w = FIXED_MIN_COLUMN);
        break;
    }
    widths.iter().all(|w| w.is_finite() && *w >= 0.0).then_some(widths)
}
