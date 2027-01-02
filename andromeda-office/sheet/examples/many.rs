//! Draws the first part of each file on a list, for looking over: list, folder for the pictures, width, height.

use andromeda_sheet::paint::{Painter, View};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let (w, h): (u32, u32) = (a[2].parse().unwrap(), a[3].parse().unwrap());
    wordcraft_fonts::FontDb::global().load_system_fonts();
    for line in std::fs::read_to_string(&a[0]).unwrap().lines() {
        let (id, path) = line.split_once('\t').unwrap();
        let (path, sheet) = path.split_once('\t').map_or((path, 0), |(p, s)| (p, s.parse().unwrap()));
        let bytes = std::fs::read(path).unwrap();
        let Ok((wb, _)) = gridcraft_engine::io::open_bytes_with(path, &bytes, None, false) else {
            println!("{id} not opened");
            continue;
        };
        let t = std::time::Instant::now();
        let Some(px) = Painter::default().draw(&wb, 1, sheet, View { scale: 1.0, x: 0.0, y: 0.0, w, h }) else { continue };
        println!("{id} {:?}", t.elapsed());
        let mut out = format!("P6\n{w} {h}\n255\n").into_bytes();
        out.extend(px.chunks_exact(4).flat_map(|q| [q[2], q[1], q[0]]));
        std::fs::write(format!("{}/{id}.ppm", a[1]), out).unwrap();
    }
}
