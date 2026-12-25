//! Reading order: the page is cut into columns and blocks, then each block is read row by row. By rows alone, columns
//! would mix.

use crate::geom::{Quad, size};

/// A gap this many line heights wide may part two columns.
const GUTTER: f32 = 0.8;
/// A gap this many line heights high may part two blocks,
const BREAK: f32 = 0.8;
/// when it is also this much more than the usual gap between lines: a list with wide spacing stays one block.
const UNUSUAL: f32 = 1.8;
/// Lines this many times as long as high are running text, not the cells of a table.
const PROSE: f32 = 8.0;

/// A line's upright box once the page's tilt is taken out.
#[derive(Clone, Copy)]
struct Item {
    line: usize,
    x0: f32,
    y0: f32,
    x1: f32,
    y1: f32,
}

impl Item {
    fn height(&self) -> f32 {
        self.y1 - self.y0
    }

    fn middle(&self) -> f32 {
        f32::midpoint(self.y0, self.y1)
    }
}

fn median(mut values: Vec<f32>) -> f32 {
    values.sort_by(f32::total_cmp);
    values.get(values.len() / 2).copied().unwrap_or_default()
}

/// The angle of the long lines.
fn tilt(quads: &[Quad]) -> f32 {
    let angles = quads.iter().filter(|q| {
        let [width, height] = size(q);
        width > 3.0 * height
    });
    median(angles.map(|q| (q[1][1] - q[0][1]).atan2(q[1][0] - q[0][0])).collect())
}

fn items(quads: &[Quad]) -> Vec<Item> {
    let (sin, cos) = (-tilt(quads)).sin_cos();
    let item = |(line, quad): (usize, &Quad)| {
        // The middle turns with the page; the box keeps the line's own width and height.
        let [x, y] = crate::geom::centre(quad);
        let (x, y) = (x * cos - y * sin, x * sin + y * cos);
        let [width, height] = size(quad);
        Item { line, x0: x - width / 2.0, y0: y - height / 2.0, x1: x + width / 2.0, y1: y + height / 2.0 }
    };
    quads.iter().enumerate().map(item).collect()
}

/// The runs of `items` that no gap over `least` parts, along one axis; `span` gives an item's start and end on it.
fn runs(items: &[Item], least: f32, span: impl Fn(&Item) -> (f32, f32)) -> Vec<Vec<Item>> {
    let mut sorted = items.to_vec();
    sorted.sort_by(|a, b| span(a).0.total_cmp(&span(b).0));
    let mut runs: Vec<Vec<Item>> = Vec::new();
    let mut end = f32::NEG_INFINITY;
    for item in sorted {
        let (from, to) = span(&item);
        match runs.last_mut() {
            Some(run) if from - end <= least => run.push(item),
            _ => runs.push(vec![item]),
        }
        end = end.max(to);
    }
    runs
}

/// Whether two sides of a gutter are read one after the other, and not row by row as a table or a menu with prices.
fn columns(left: &[Item], right: &[Item], height: f32) -> bool {
    if left.len() < 2 || right.len() < 2 {
        return false;
    }
    let prose = |side: &[Item]| median(side.iter().map(|i| i.x1 - i.x0).collect()) >= PROSE * height;
    let beside = |item: &&Item| left.iter().any(|other| (other.middle() - item.middle()).abs() < height / 2.0);
    (prose(left) && prose(right)) || right.iter().filter(beside).count() * 2 < right.len()
}

/// The two sides of the widest gutter that parts columns.
fn gutter(items: &[Item], height: f32) -> Option<(Vec<Item>, Vec<Item>)> {
    let runs = runs(items, GUTTER * height, |i| (i.x0, i.x1));
    let gap = |at: usize| {
        let right = runs[at].iter().map(|i| i.x0).fold(f32::INFINITY, f32::min);
        let left = runs[..at].iter().flatten().map(|i| i.x1).fold(f32::NEG_INFINITY, f32::max);
        right - left
    };
    let mut cuts: Vec<usize> = (1..runs.len()).collect();
    cuts.sort_by(|&a, &b| gap(b).total_cmp(&gap(a)));
    cuts.into_iter().find_map(|at| {
        let (left, right) = (runs[..at].concat(), runs[at..].concat());
        columns(&left, &right, height).then_some((left, right))
    })
}

/// The gap under each line to the next one below it in its column.
fn usual_gap(items: &[Item]) -> f32 {
    let below = |a: &Item| {
        let under = items.iter().filter(|b| b.middle() > a.y1 && b.x0 < a.x1 && a.x0 < b.x1);
        under.map(|b| (b.y0 - a.y1).max(0.0)).min_by(f32::total_cmp)
    };
    median(items.iter().filter_map(below).collect())
}

/// The bands of `items` from top to bottom: apart at unusual gaps, but together as long as they share columns, so
/// that aligned paragraphs of two columns are not read across.
fn bands(items: &[Item], height: f32) -> Vec<Vec<Item>> {
    let least = (BREAK * height).max(UNUSUAL * usual_gap(items));
    let mut bands: Vec<Vec<Item>> = Vec::new();
    for run in runs(items, least, |i| (i.y0, i.y1)) {
        if let Some(last) = bands.last_mut() {
            let joined = [last.as_slice(), &run].concat();
            if gutter(&joined, height).is_some() {
                *last = joined;
                continue;
            }
        }
        bands.push(run);
    }
    bands
}

/// Row by row, left to right inside a row.
fn rows(mut items: Vec<Item>) -> Vec<usize> {
    items.sort_by(|a, b| a.middle().total_cmp(&b.middle()));
    let mut rows: Vec<Vec<Item>> = Vec::new();
    for item in items {
        match rows.last_mut() {
            Some(row) if item.middle() - row[0].middle() < item.height().min(row[0].height()) / 2.0 => row.push(item),
            _ => rows.push(vec![item]),
        }
    }
    let by_left = |mut row: Vec<Item>| {
        row.sort_by(|a, b| a.x0.total_cmp(&b.x0));
        row.into_iter().map(|i| i.line)
    };
    rows.into_iter().flat_map(by_left).collect()
}

fn cut(items: &[Item], block: &mut u32, out: &mut Vec<(usize, u32)>) {
    let height = median(items.iter().map(Item::height).collect());
    if let Some((left, right)) = gutter(items, height) {
        cut(&left, block, out);
        cut(&right, block, out);
        return;
    }
    let mut bands = bands(items, height);
    if bands.len() > 1 {
        for band in &bands {
            cut(band, block, out);
        }
        return;
    }
    let items = bands.pop().unwrap_or_default();
    out.extend(rows(items).into_iter().map(|line| (line, *block)));
    *block += 1;
}

/// Each line's index in reading order, with the number of its block.
pub fn order(quads: &[Quad]) -> Vec<(usize, u32)> {
    let mut out = Vec::with_capacity(quads.len());
    if !quads.is_empty() {
        cut(&items(quads), &mut 0, &mut out);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn line(x: f32, y: f32, width: f32) -> Quad {
        [[x, y], [x + width, y], [x + width, y + 20.0], [x, y + 20.0]]
    }

    fn read(quads: &[Quad]) -> (Vec<usize>, Vec<u32>) {
        order(quads).into_iter().unzip()
    }

    #[test]
    fn two_columns_under_a_heading_are_read_one_after_the_other() {
        // Heading, then two columns of two paragraphs each, their breaks level with each other. Listed row by row.
        let mut quads = vec![line(0.0, 0.0, 700.0)];
        for y in [70.0, 94.0, 180.0, 204.0] {
            quads.push(line(0.0, y, 300.0));
            quads.push(line(360.0, y, 300.0));
        }
        let (lines, blocks) = read(&quads);
        assert_eq!(lines, [0, 1, 3, 5, 7, 2, 4, 6, 8]);
        assert_eq!(blocks, [0, 1, 1, 2, 2, 3, 3, 4, 4]);
    }

    #[test]
    fn a_menu_with_prices_is_read_row_by_row_in_one_block() {
        let mut quads = Vec::new();
        for y in [0.0, 50.0, 100.0] {
            quads.push(line(500.0, y, 60.0));
            quads.push(line(0.0, y, 150.0));
        }
        assert_eq!(read(&quads), (vec![1, 0, 3, 2, 5, 4], vec![0; 6]));
    }

    #[test]
    fn a_list_beside_text_that_does_not_line_up_is_a_column_of_its_own() {
        let mut quads: Vec<Quad> = [0.0, 60.0, 120.0].into_iter().map(|y| line(0.0, y, 80.0)).collect();
        quads.extend([13.0, 37.0, 85.0, 109.0].into_iter().map(|y| line(200.0, y, 120.0)));
        assert_eq!(read(&quads).0, [0, 1, 2, 3, 4, 5, 6]);
    }

    #[test]
    fn a_tilted_page_keeps_its_rows() {
        let turn = |q: Quad| q.map(|[x, y]| [x * 0.996 - y * 0.087, x * 0.087 + y * 0.996]);
        let quads: Vec<Quad> = [(0.0, 0.0), (400.0, 0.0), (0.0, 30.0), (400.0, 30.0)]
            .into_iter()
            .map(|(x, y)| turn(line(x, y, 100.0)))
            .collect();
        assert_eq!(read(&quads).0, [0, 1, 2, 3]);
    }
}
