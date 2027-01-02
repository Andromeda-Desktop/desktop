//! places OUT WIDTH FILE...: for each file OUT/name.tsv, where every word stands (slide, x, baseline, size, word), and with a
//! WIDTH above 0 a picture of every slide, OUT/name/p-001.png; a number after the file is the one slide to draw. To hold against the pages that PowerPoint made.
use std::fmt::Write as _;
use std::time::Instant;

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let [out, width, files @ ..] = &args[..] else { return };
    let width: f64 = width.parse().unwrap_or(0.0);
    andromeda_slides::load_fonts();
    let one: Option<usize> = files.last().and_then(|n| n.parse().ok());
    for file in files {
        let name = std::path::Path::new(file).file_stem().unwrap_or_default().to_string_lossy().to_string();
        let Ok(bytes) = std::fs::read(file) else { continue };
        let t = Instant::now();
        let mut deck = match andromeda_slides::Slides::open(&bytes) {
            Ok(d) => d,
            Err(e) => {
                println!("{name} REFUSED {e:?} {}ms", t.elapsed().as_millis());
                continue;
            }
        };
        deck.keep_dates();
        let opened = t.elapsed().as_millis();
        let (w, _) = deck.size();
        let mut table = String::new();
        let t = Instant::now();
        for i in 0..deck.count() {
            for word in deck.words(i) {
                let _ = writeln!(table, "{}\t{:.2}\t{:.2}\t{:.1}\t{}", i + 1, word.start.0, word.start.1, word.size, word.text);
            }
        }
        let _ = std::fs::write(format!("{out}/{name}.tsv"), table);
        let words = t.elapsed().as_millis();
        let t = Instant::now();
        let mut slowest = 0;
        if width > 0.0 {
            let _ = std::fs::create_dir_all(format!("{out}/{name}"));
            for i in (0..deck.count()).filter(|i| one.is_none_or(|n| n == i + 1)) {
                let began = Instant::now();
                let image = deck.picture(i, width / w);
                slowest = slowest.max(began.elapsed().as_millis());
                let _ = std::fs::write(format!("{out}/{name}/p-{:03}.png", i + 1), image.to_png());
            }
        }
        println!("{name} slides={} open={opened}ms words={words}ms draw={}ms slowest={slowest}ms", deck.count(), t.elapsed().as_millis());
    }
}
