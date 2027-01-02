//! Draws a part of a sheet to a PPM picture: file, sheet, scale, x, y, width, height, out.

use andromeda_sheet::paint::{Painter, View};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let n = |i: usize, or: f64| a.get(i).and_then(|v| v.parse().ok()).unwrap_or(or);
    wordcraft_fonts::FontDb::global().load_system_fonts();
    let bytes = std::fs::read(&a[0]).unwrap();
    let t = std::time::Instant::now();
    let wb = gridcraft_engine::io::open_bytes_with(&a[0], &bytes, None, false).unwrap().0;
    eprintln!("open {:?}", t.elapsed());
    eprintln!("{:?}", wb.sheets.iter().map(|s| (s.name.as_str(), s.used_range().map(|u| (u.end.row, u.end.col)))).collect::<Vec<_>>());
    let mut p = Painter::default();
    let v = View { scale: n(2, 1.0), x: n(3, 0.0), y: n(4, 0.0), w: n(5, 1400.0) as u32, h: n(6, 900.0) as u32 };
    for _ in 0..3 {
        let t = std::time::Instant::now();
        let items = p.items(&wb, 1, n(1, 0.0) as usize, v).unwrap();
        eprintln!("items {} in {:?}", items.len(), t.elapsed());
    }
    if a.len() > 8 {
        for i in p.items(&wb, 1, n(1, 0.0) as usize, v).unwrap().iter().filter(|i| !matches!(i, wordcraft_layout::display::Draw::Fill { .. })).take(3) {
            eprintln!("{i:?}");
        }
    }
    let t = std::time::Instant::now();
    let px = p.draw(&wb, 1, n(1, 0.0) as usize, v).unwrap();
    eprintln!("draw {:?}", t.elapsed());
    let mut out = format!("P6\n{} {}\n255\n", v.w, v.h).into_bytes();
    out.extend(px.chunks_exact(4).flat_map(|q| [q[2], q[1], q[0]]));
    std::fs::write(&a[7], out).unwrap();
}
