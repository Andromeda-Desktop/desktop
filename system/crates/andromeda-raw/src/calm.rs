//! Takes the coloured grain out of a photo made in little light. Light and dark stay as they are, to the pixel.

use crate::picture::by_rows;

/// A photo in the square root of its light, where grain is about as strong in the dark as in the light.
pub struct Rooted {
    pub width: usize,
    pub height: usize,
    pub rgb: Vec<[u16; 3]>,
}

impl Rooted {
    pub fn linear(&self, x: usize, y: usize) -> [f32; 3] {
        self.rgb[y * self.width + x].map(|v| (f32::from(v) / 65535.0).powi(2))
    }
}

/// The light, then red and blue against green, each at half its size.
type Split = [i16; 3];
fn split([r, g, b]: [u16; 3]) -> Split {
    let [r, g, b] = [r, g, b].map(i32::from);
    [(r + 2 * g + b) / 8, (r - g) / 2, (b - g) / 2].map(|v| v as i16)
}
fn joined(v: Split) -> [u16; 3] {
    let [light, red, blue] = v.map(i32::from);
    let green = 2 * light - i32::midpoint(red, blue);
    [green + 2 * red, green, green + 2 * blue].map(|v| v.clamp(0, 65535) as u16)
}

/// How strong the grain is in the light and in the colours: the middle one of the differences to the pixels around.
fn grain(photo: &[Split], (w, h): (usize, usize)) -> (f32, f32) {
    if w < 16 || h < 16 {
        return (0.0, 0.0);
    }
    let step = (w * h / 60_000).max(1) | 1;
    let (mut light, mut colour) = (vec![], vec![]);
    for at in (w * 2..w * (h - 2)).step_by(step) {
        let x = at % w;
        if x < 2 || x + 2 >= w {
            continue;
        }
        let around = [at - 2, at + 2, at - 2 * w, at + 2 * w].map(|i| photo[i]);
        let here = photo[at];
        let off = |c: usize| (i32::from(here[c]) - around.iter().map(|a| i32::from(a[c])).sum::<i32>() / 4).abs();
        light.push(off(0));
        colour.push(off(1).midpoint(off(2)));
    }
    let middle = |v: &mut Vec<i32>| {
        let at = v.len() / 2;
        if v.is_empty() { 0.0 } else { *v.select_nth_unstable(at).1 as f32 * 1.3 }
    };
    (middle(&mut light), middle(&mut colour))
}

/// Less than this doesn't show.
const CLEAN: f32 = 130.0;

pub fn calm(photo: &mut Rooted) {
    let (w, h) = (photo.width, photo.height);
    let mut now = vec![[0_i16; 3]; photo.rgb.len()];
    by_rows(&mut now, w, |y, row| row.iter_mut().zip(&photo.rgb[y * w..]).for_each(|(to, from)| *to = split(*from)));
    let (light, colour) = grain(&now, (w, h));
    log::debug!("grain {light:.0} light, {colour:.0} colour");
    if colour < CLEAN {
        return;
    }
    // The photo's own memory holds every other step.
    let mut next: Vec<Split> = std::mem::take(&mut photo.rgb).into_iter().map(|_| [0; 3]).collect();
    by_rows(&mut next, w, |y, row| {
        for (x, out) in row.iter_mut().enumerate() {
            *out = without_sparks(&now, (w, h), x, y, 7.0 * colour);
        }
    });
    std::mem::swap(&mut now, &mut next);
    let near_light = 1.0 / (3.0 * light.max(100.0)).powi(2);
    let near_colour = 1.0 / (4.0 * colour).powi(2);
    // Across and down in turn, then the same from farther away.
    for (reach, down) in [(1, false), (1, true), (3, false), (3, true)] {
        let from = &now;
        let (side, step) = if down { (h, w) } else { (w, 1) };
        by_rows(&mut next, w, |y, row| {
            for (x, out) in row.iter_mut().enumerate() {
                let at = y * w + x;
                let place = if down { y } else { x };
                let here = from[at].map(f32::from);
                let (mut red, mut blue, mut all) = (here[1] * 6.0, here[2] * 6.0, 6.0);
                let mut add = |there: usize, share: f32| {
                    let there = from[there].map(f32::from);
                    let off = [there[0] - here[0], there[1] - here[1], there[2] - here[2]];
                    let far = off[0] * off[0] * near_light + (off[1] * off[1] + off[2] * off[2]) * near_colour;
                    let share = share / (1.0 + far * far);
                    red += there[1] * share;
                    blue += there[2] * share;
                    all += share;
                };
                for (by, share) in [(2 * reach, 1.0), (reach, 4.0)] {
                    if place >= by {
                        add(at - by * step, share);
                    }
                    if place + by < side {
                        add(at + by * step, share);
                    }
                }
                *out = [from[at][0], (red / all) as i16, (blue / all) as i16];
            }
        });
        std::mem::swap(&mut now, &mut next);
    }
    photo.rgb = now.into_iter().map(joined).collect();
}

/// A single bright spot of one colour in little light is a fault of the sensor: it gets the colour around it, and no more
/// light than there. A star or a lamp is lighter in every colour and stays.
fn without_sparks(photo: &[Split], (w, h): (usize, usize), x: usize, y: usize, least: f32) -> Split {
    const AWAY: usize = 3;
    let at = y * w + x;
    let mut here = photo[at];
    if x < AWAY || y < AWAY || x + AWAY >= w || y + AWAY >= h {
        return here;
    }
    let (across, down) = (AWAY, AWAY * w);
    let around = [
        at - across,
        at + across,
        at - down,
        at + down,
        at - down - across,
        at - down + across,
        at + down - across,
        at + down + across,
    ]
    .map(|i| photo[i]);
    let mut spark = false;
    for c in 1..3 {
        let (low, high) = around.iter().fold((i16::MAX, i16::MIN), |(l, h), a| (l.min(a[c]), h.max(a[c])));
        let v = f32::from(here[c]);
        if v > f32::from(high) + least || v < f32::from(low) - least {
            here[c] = (around.iter().map(|a| i32::from(a[c])).sum::<i32>() / 8) as i16;
            spark = true;
        }
    }
    if spark {
        here[0] = here[0].min(around.iter().map(|a| a[0]).max().unwrap_or(here[0]));
    }
    here
}
