//! Places in a picture, in its pixels.

pub type Point = [f32; 2];

/// Corners clockwise from the start of the text: top left, top right, bottom right, bottom left.
pub type Quad = [Point; 4];

pub fn dist(a: Point, b: Point) -> f32 {
    (a[0] - b[0]).hypot(a[1] - b[1])
}

pub fn lerp(a: Point, b: Point, t: f32) -> Point {
    [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t]
}

/// Left, top, right and bottom of the upright box around the corners.
pub fn bounds(quad: &Quad) -> [f32; 4] {
    let start = [f32::INFINITY, f32::INFINITY, f32::NEG_INFINITY, f32::NEG_INFINITY];
    quad.iter().fold(start, |b, p| [b[0].min(p[0]), b[1].min(p[1]), b[2].max(p[0]), b[3].max(p[1])])
}

pub fn centre(quad: &Quad) -> Point {
    [quad.iter().map(|p| p[0]).sum::<f32>() / 4.0, quad.iter().map(|p| p[1]).sum::<f32>() / 4.0]
}

/// Along the line, then across it.
pub fn size(quad: &Quad) -> [f32; 2] {
    let width = f32::midpoint(dist(quad[0], quad[1]), dist(quad[3], quad[2]));
    let height = f32::midpoint(dist(quad[0], quad[3]), dist(quad[1], quad[2]));
    [width, height]
}

/// The quad grown by `by` of its height on every side.
pub fn padded(quad: &Quad, by: f32) -> Quad {
    let [_, height] = size(quad);
    let unit = |from: Point, to: Point| {
        let length = dist(from, to).max(1.0);
        [(to[0] - from[0]) / length, (to[1] - from[1]) / length]
    };
    let (along, down) = (unit(quad[0], quad[1]), unit(quad[0], quad[3]));
    let grow = by * height;
    let move_by = |p: Point, u: f32, v: f32| {
        [p[0] + (along[0] * u + down[0] * v) * grow, p[1] + (along[1] * u + down[1] * v) * grow]
    };
    [move_by(quad[0], -1.0, -1.0), move_by(quad[1], 1.0, -1.0), move_by(quad[2], 1.0, 1.0), move_by(quad[3], -1.0, 1.0)]
}

/// The part of a line from `from` to `to`, both fractions of its length.
pub fn part(quad: &Quad, from: f32, to: f32) -> Quad {
    [lerp(quad[0], quad[1], from), lerp(quad[0], quad[1], to), lerp(quad[3], quad[2], to), lerp(quad[3], quad[2], from)]
}

/// The same corners, the text starting `by` corners further on.
pub fn turned(quad: &Quad, by: usize) -> Quad {
    std::array::from_fn(|i| quad[(i + by) % 4])
}

#[cfg(test)]
mod tests {
    use super::*;

    const LINE: Quad = [[10.0, 20.0], [110.0, 20.0], [110.0, 40.0], [10.0, 40.0]];

    #[test]
    fn a_quad_grows_on_every_side_and_cuts_along_its_text() {
        assert_eq!(padded(&LINE, 0.1), [[8.0, 18.0], [112.0, 18.0], [112.0, 42.0], [8.0, 42.0]]);
        assert_eq!(part(&LINE, 0.25, 0.5), [[35.0, 20.0], [60.0, 20.0], [60.0, 40.0], [35.0, 40.0]]);
        // Read from the other end, the first quarter lies at the right.
        assert_eq!(part(&turned(&LINE, 2), 0.0, 0.25), [[110.0, 40.0], [85.0, 40.0], [85.0, 20.0], [110.0, 20.0]]);
    }
}
