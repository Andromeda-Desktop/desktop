//! What a colour of a PDF looks like on a screen: names of inks and their shades come with a function that tells it.

use crate::doc::Doc;
use crate::object::{Dict, Obj};
use crate::qpdf::Decode;

type Rgb = [f64; 3];

/// Colours in the spaces every file has, by how many numbers there are.
#[must_use]
pub fn plain(n: &[f64]) -> Option<Rgb> {
    Some(match n {
        [v] => [*v; 3],
        [r, g, b] => [*r, *g, *b],
        [c, m, y, k] => ink(*c, *m, *y, *k),
        _ => return None,
    })
}

/// Four inks on paper. Black alone stays black, as words are meant to be.
fn ink(c: f64, m: f64, y: f64, k: f64) -> Rgb {
    let [c, m, y, k] = [c, m, y, k].map(|v| v.clamp(0.0, 1.0));
    if c + m + y < 0.01 {
        return [1.0 - k; 3];
    }
    // What the inks give when they are printed over each other, all of each: cyan, magenta and yellow as the bits.
    const FULL: [Rgb; 8] = [
        [1.0, 1.0, 1.0], [0.0, 0.68, 0.94], [0.93, 0.0, 0.55], [0.18, 0.19, 0.57], [1.0, 0.95, 0.0], [0.0, 0.65, 0.31], [0.93, 0.11, 0.14], [0.21, 0.21, 0.22],
    ];
    let mut out = [0.0; 3];
    for (i, full) in FULL.iter().enumerate() {
        let part = |bit: usize, v: f64| if i & bit != 0 { v } else { 1.0 - v };
        let share = part(1, c) * part(2, m) * part(4, y);
        for (o, f) in out.iter_mut().zip(full) {
            *o += share * f * (1.0 - k);
        }
    }
    out
}

/// A colour in a space of the resources, or one that `space` names itself.
#[must_use]
pub fn rgb(doc: &Doc, resources: &Dict, space: &[u8], n: &[f64]) -> Rgb {
    let named = doc.at(&doc.dict_at(resources, "ColorSpace"), &String::from_utf8_lossy(space));
    let space = if named.is_null() { Obj::Name(space.to_vec()) } else { named };
    of(doc, &space, n, 0).unwrap_or([0.0; 3])
}

fn of(doc: &Doc, space: &Obj, n: &[f64], depth: usize) -> Option<Rgb> {
    let space = doc.resolve(space);
    let parts = space.array().unwrap_or_default();
    let kind = parts.first().map_or_else(|| space.clone(), |k| doc.resolve(k));
    if depth > 6 {
        return None;
    }
    match kind.name()? {
        b"Separation" | b"DeviceN" => {
            let names = doc.resolve(parts.get(1)?);
            if names.name() == Some(b"None") {
                return Some([1.0; 3]);
            }
            let told = function(doc, parts.get(3)?, n, 0).and_then(|v| of(doc, parts.get(2)?, &v, depth + 1));
            Some(told.unwrap_or([1.0 - n.first()?; 3]))
        }
        b"Lab" => {
            let [l, a, b] = n else { return None };
            let white = parts.get(1).map(|d| doc.numbers_at(doc.resolve(d).dict().unwrap_or(&Dict::new()), "WhitePoint")).filter(|w| w.len() == 3).unwrap_or_else(|| vec![0.9505, 1.0, 1.089]);
            let mid = (l + 16.0) / 116.0;
            let back = |v: f64| if v > 6.0 / 29.0 { v * v * v } else { 108.0 / 841.0 * (v - 4.0 / 29.0) };
            let (x, y, z) = (white[0] * back(mid + a / 500.0), white[1] * back(mid), white[2] * back(mid - b / 200.0));
            // Seen under the light that screens are made for.
            let (x, z) = (x * 0.9505 / white[0].max(0.1), z * 1.089 / white[2].max(0.1));
            let bent = |v: f64| if v <= 0.003_130_8 { 12.92 * v } else { 1.055 * v.max(0.0).powf(1.0 / 2.4) - 0.055 };
            Some([3.2406 * x - 1.5372 * y - 0.4986 * z, -0.9689 * x + 1.8758 * y + 0.0415 * z, 0.0557 * x - 0.204 * y + 1.057 * z].map(bent))
        }
        b"Indexed" | b"I" => {
            let base = doc.resolve(parts.get(1)?);
            let count = inks(doc, &base);
            let table = match (parts.get(3)?, doc.resolve(parts.get(3)?)) {
                (_, Obj::Str(s)) => s,
                (Obj::Ref(id), _) => doc.data(*id, Decode::General)?,
                _ => return None,
            };
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let at = n.first()?.max(0.0) as usize * count;
            let own: Vec<f64> = table.get(at..at + count)?.iter().map(|b| f64::from(*b) / 255.0).collect();
            of(doc, &base, &own, depth + 1)
        }
        b"Pattern" => None,
        _ => plain(n),
    }
}

/// How many numbers a colour of a space has.
fn inks(doc: &Doc, space: &Obj) -> usize {
    let parts = space.array().unwrap_or_default();
    match parts.first().map_or_else(|| space.clone(), |k| doc.resolve(k)).name().unwrap_or_default() {
        b"DeviceGray" | b"CalGray" | b"G" | b"Separation" => 1,
        b"DeviceCMYK" | b"CMYK" => 4,
        b"ICCBased" => parts.get(1).and_then(|s| doc.resolve(s).dict().and_then(|d| doc.at(d, "N").int())).and_then(|n| usize::try_from(n).ok()).unwrap_or(3).clamp(1, 4),
        b"DeviceN" => parts.get(1).and_then(|n| doc.resolve(n).array().map(<[Obj]>::len)).unwrap_or(1),
        _ => 3,
    }
}

/// What a function of the file gives for `x`.
fn function(doc: &Doc, f: &Obj, x: &[f64], depth: usize) -> Option<Vec<f64>> {
    let id = f.id();
    let object = doc.resolve(f);
    if let Some(all) = object.array() {
        return all.iter().map(|f| function(doc, f, x, depth + 1)?.first().copied()).collect();
    }
    let d = object.dict().filter(|_| depth < 6)?;
    let domain = doc.numbers_at(d, "Domain");
    let x: Vec<f64> = x.iter().enumerate().map(|(i, v)| bound(*v, domain.get(2 * i..2 * i + 2))).collect();
    let range = doc.numbers_at(d, "Range");
    let out = match doc.at(d, "FunctionType").int()? {
        0 => {
            let sizes: Vec<usize> = doc.numbers_at(d, "Size").iter().map(|v| {
                #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
                let n = v.max(1.0) as usize;
                n
            }).collect();
            let (bits, many) = (u32::try_from(doc.at(d, "BitsPerSample").int()?).ok()?, range.len() / 2);
            let data = doc.data(id?, Decode::General)?;
            if sizes.len() != x.len() || !matches!(bits, 1 | 2 | 4 | 8 | 12 | 16 | 24 | 32) || many == 0 {
                return None;
            }
            let (encode, decode) = (doc.numbers_at(d, "Encode"), doc.numbers_at(d, "Decode"));
            // Between the samples around it on each side, by how near they are.
            let mut near: Vec<(usize, f64)> = vec![(0, 1.0)];
            let mut step = 1;
            for (i, v) in x.iter().enumerate() {
                #[allow(clippy::cast_precision_loss)]
                let last = (sizes[i] - 1) as f64;
                let e = encode.get(2 * i..2 * i + 2).map_or((0.0, last), |e| (e[0], e[1]));
                let span = domain.get(2 * i..2 * i + 2).map_or((0.0, 1.0), |s| (s[0], s[1]));
                let at = (e.0 + (v - span.0) / (span.1 - span.0).max(1e-9) * (e.1 - e.0)).clamp(0.0, last);
                #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
                let low = at as usize;
                let part = at - at.floor();
                let high = (low + 1).min(sizes[i] - 1);
                near = near.iter().flat_map(|(o, w)| [(o + low * step, w * (1.0 - part)), (o + high * step, w * part)]).filter(|n| n.1 > 0.0).collect();
                step = step.checked_mul(sizes[i])?;
            }
            let most = (2.0_f64).powi(i32::try_from(bits).ok()?) - 1.0;
            let sample = |n: usize| -> Option<f64> {
                let from = n.checked_mul(bits as usize)?;
                let mut v = 0_u64;
                for b in from..from + bits as usize {
                    v = v << 1 | u64::from(data.get(b / 8)? >> (7 - b % 8) & 1);
                }
                #[allow(clippy::cast_precision_loss)]
                Some(v as f64 / most)
            };
            (0..many).map(|k| {
                let sum = near.iter().map(|(n, w)| Some(sample(n * many + k)? * w)).sum::<Option<f64>>()?;
                let to = decode.get(2 * k..2 * k + 2).unwrap_or(&range[2 * k..2 * k + 2]);
                Some(to[0] + sum * (to[1] - to[0]))
            }).collect::<Option<Vec<_>>>()?
        }
        2 => {
            let (from, to) = (doc.numbers_at(d, "C0"), doc.numbers_at(d, "C1"));
            let (from, to) = (if from.is_empty() { vec![0.0] } else { from }, if to.is_empty() { vec![1.0] } else { to });
            let t = x.first()?.powf(doc.at(d, "N").number()?);
            from.iter().zip(&to).map(|(a, b)| a + t * (b - a)).collect()
        }
        3 => {
            let (v, bounds, encode) = (*x.first()?, doc.numbers_at(d, "Bounds"), doc.numbers_at(d, "Encode"));
            let k = bounds.iter().filter(|b| v >= **b).count();
            let parts = doc.at(d, "Functions");
            let part = parts.array()?.get(k.min(parts.array()?.len().checked_sub(1)?))?;
            let low = if k == 0 { *domain.first()? } else { bounds[k - 1] };
            let high = bounds.get(k).or(domain.get(1)).copied()?;
            let e = encode.get(2 * k..2 * k + 2).unwrap_or(&[0.0, 1.0]);
            let at = if high > low { (v - low) / (high - low) } else { 0.0 };
            function(doc, part, &[e[0] + at * (e[1] - e[0])], depth + 1)?
        }
        4 => {
            let code = doc.data(id?, Decode::General)?;
            let mut stack = x.clone();
            let mut words = Vec::new();
            for word in String::from_utf8_lossy(&code).replace('{', " { ").replace('}', " } ").split_whitespace() {
                words.push(word.to_owned());
            }
            run(words.get(1..words.len().checked_sub(1)?)?, &mut stack, &mut 10_000)?;
            stack
        }
        _ => return None,
    };
    Some(out.iter().enumerate().map(|(i, v)| bound(*v, range.get(2 * i..2 * i + 2))).collect())
}

fn bound(v: f64, by: Option<&[f64]>) -> f64 {
    by.map_or(v, |b| v.max(b[0]).min(b[1].max(b[0])))
}

/// Where the part that begins at `from` with "{" ends.
fn end(words: &[String], from: usize) -> Option<usize> {
    let mut depth = 0;
    for (i, w) in words.iter().enumerate().skip(from) {
        match w.as_str() {
            "{" => depth += 1,
            "}" => {
                depth -= 1;
                if depth == 0 {
                    return Some(i);
                }
            }
            _ => {}
        }
    }
    None
}

/// The little language that such a function may be written in.
fn run(words: &[String], s: &mut Vec<f64>, left: &mut usize) -> Option<()> {
    let mut i = 0;
    while i < words.len() {
        *left = left.checked_sub(1)?;
        let word = words[i].as_str();
        if word == "{" {
            let one = end(words, i)?;
            if words.get(one + 1).is_some_and(|w| w == "{") {
                let two = end(words, one + 1)?;
                if words.get(two + 1)? != "ifelse" {
                    return None;
                }
                let part = if s.pop()? != 0.0 { &words[i + 1..one] } else { &words[one + 2..two] };
                run(part, s, left)?;
                i = two + 2;
            } else {
                if words.get(one + 1)? != "if" {
                    return None;
                }
                if s.pop()? != 0.0 {
                    run(&words[i + 1..one], s, left)?;
                }
                i = one + 2;
            }
            continue;
        }
        i += 1;
        if let Ok(v) = word.parse::<f64>() {
            s.push(v);
            continue;
        }
        let yes = |b: bool| if b { 1.0 } else { 0.0 };
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        match word {
            "pop" => drop(s.pop()?),
            "dup" => s.push(*s.last()?),
            "exch" => {
                let n = s.len().checked_sub(2)?;
                s.swap(n, n + 1);
            }
            "copy" => {
                let n = s.pop()? as usize;
                s.extend_from_within(s.len().checked_sub(n)?..);
            }
            "index" => {
                let n = s.pop()? as usize;
                s.push(*s.get(s.len().checked_sub(n + 1)?)?);
            }
            "roll" => {
                let (j, n) = (s.pop()? as i64, s.pop()? as usize);
                let from = s.len().checked_sub(n)?;
                if n > 0 {
                    s[from..].rotate_right(j.rem_euclid(i64::try_from(n).ok()?) as usize);
                }
            }
            "true" => s.push(1.0),
            "false" => s.push(0.0),
            "abs" | "neg" | "ceiling" | "floor" | "round" | "truncate" | "sqrt" | "sin" | "cos" | "ln" | "log" | "cvi" | "cvr" | "not" => {
                let a = s.pop()?;
                s.push(match word {
                    "abs" => a.abs(),
                    "neg" => -a,
                    "ceiling" => a.ceil(),
                    "floor" => a.floor(),
                    "round" => a.round(),
                    "truncate" | "cvi" => a.trunc(),
                    "sqrt" => a.max(0.0).sqrt(),
                    "sin" => a.to_radians().sin(),
                    "cos" => a.to_radians().cos(),
                    "ln" => a.max(1e-300).ln(),
                    "log" => a.max(1e-300).log10(),
                    "not" => yes(a == 0.0),
                    _ => a,
                });
            }
            _ => {
                let (b, a) = (s.pop()?, s.pop()?);
                s.push(match word {
                    "add" => a + b,
                    "sub" => a - b,
                    "mul" => a * b,
                    "div" => if b == 0.0 { 0.0 } else { a / b },
                    "idiv" => if b.trunc() == 0.0 { 0.0 } else { (a.trunc() / b.trunc()).trunc() },
                    "mod" => if b.trunc() == 0.0 { 0.0 } else { a.trunc() % b.trunc() },
                    "exp" => a.powf(b),
                    "atan" => a.atan2(b).to_degrees().rem_euclid(360.0),
                    "eq" => yes((a - b).abs() < 1e-12),
                    "ne" => yes((a - b).abs() >= 1e-12),
                    "gt" => yes(a > b),
                    "ge" => yes(a >= b),
                    "lt" => yes(a < b),
                    "le" => yes(a <= b),
                    "and" => yes(a != 0.0 && b != 0.0),
                    "or" => yes(a != 0.0 || b != 0.0),
                    "xor" => yes((a != 0.0) != (b != 0.0)),
                    _ => return None,
                });
            }
        }
    }
    Some(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn runs(code: &str, x: &[f64]) -> Option<Vec<f64>> {
        let words: Vec<String> = code.replace('{', " { ").replace('}', " } ").split_whitespace().map(str::to_owned).collect();
        let mut s = x.to_vec();
        run(&words, &mut s, &mut 1000).map(|()| s)
    }

    #[test]
    fn small_programs() {
        assert_eq!(runs("dup 0.5 mul exch 1 exch sub", &[0.4]), Some(vec![0.2, 0.6]));
        assert_eq!(runs("dup 0.5 gt {pop 1} {pop 0} ifelse", &[0.4]), Some(vec![0.0]));
        assert_eq!(runs("1 2 3 3 1 roll", &[]), Some(vec![3.0, 1.0, 2.0]));
        assert_eq!(runs("add", &[1.0]), None);
        assert_eq!(runs("nonsense", &[1.0, 2.0]), None);
    }

    #[test]
    fn inks_on_paper() {
        assert_eq!(plain(&[0.0, 0.0, 0.0, 1.0]), Some([0.0; 3]));
        assert_eq!(plain(&[0.0; 4]), Some([1.0; 3]));
        let [r, g, b] = plain(&[0.0, 0.5, 1.0, 0.0]).unwrap();
        assert!(r > 0.9 && g > 0.4 && g < 0.7 && b < 0.2, "orange is {r} {g} {b}");
        assert_eq!(plain(&[0.1, 0.2]), None);
    }
}
