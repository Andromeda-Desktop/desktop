//! places OUT WIDTH FILE...: for each file OUT/name.html, where every word stands (as pdftotext -bbox tells it), and with a
//! WIDTH above 0 a picture of every slide, OUT/name/p-001.png. To hold against the pages that PowerPoint made.
use std::fmt::Write as _;
use std::time::Instant;

fn escape(t: &str) -> String {
    t.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;")
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let [out, width, files @ ..] = &args[..] else { return };
    let width: f64 = width.parse().unwrap_or(0.0);
    andromeda_slides::load_fonts();
    for file in files {
        let name = std::path::Path::new(file).file_stem().unwrap_or_default().to_string_lossy().to_string();
        let Ok(bytes) = std::fs::read(file) else { continue };
        let t = Instant::now();
        let deck = match andromeda_slides::Slides::open(&bytes) {
            Ok(d) => d,
            Err(e) => {
                println!("{name} REFUSED {e:?} {}ms", t.elapsed().as_millis());
                continue;
            }
        };
        let opened = t.elapsed().as_millis();
        let (w, h) = deck.size();
        let mut html = String::new();
        let t = Instant::now();
        for i in 0..deck.count() {
            let _ = writeln!(html, "  <page width=\"{w:.6}\" height=\"{h:.6}\">");
            for word in deck.words(i) {
                let _ = writeln!(
                    html,
                    "    <word xMin=\"{:.6}\" yMin=\"{:.6}\" xMax=\"{:.6}\" yMax=\"{:.6}\">{}</word>",
                    word.x0,
                    word.top,
                    word.x1,
                    word.bottom,
                    escape(&word.text)
                );
            }
            html.push_str("  </page>\n");
        }
        let _ = std::fs::write(format!("{out}/{name}.html"), html);
        let words = t.elapsed().as_millis();
        let t = Instant::now();
        let mut slowest = 0;
        if width > 0.0 {
            let _ = std::fs::create_dir_all(format!("{out}/{name}"));
            for i in 0..deck.count() {
                let one = Instant::now();
                let image = deck.picture(i, width / w);
                slowest = slowest.max(one.elapsed().as_millis());
                let _ = std::fs::write(format!("{out}/{name}/p-{:03}.png", i + 1), image.to_png());
            }
        }
        println!("{name} slides={} open={opened}ms words={words}ms draw={}ms slowest={slowest}ms", deck.count(), t.elapsed().as_millis());
    }
}
