//! `tried SEED OUT FILE...`: changes each file in many places by chance, and looks whether the saved file says the same as
//! the model. What differs is told.
use andromeda_word::{edit::Paper, source::Source};
use wordcraft_doc::{Block, Pos, StoryRef};

struct Dice(u64);
impl Dice {
    fn roll(&mut self, n: usize) -> usize {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 % n.max(1) as u64) as usize
    }
}

fn differs(a: &[std::sync::Arc<Block>], b: &[std::sync::Arc<Block>]) -> Option<String> {
    if a.len() != b.len() {
        return Some(format!("{} blocks, {} in the file", a.len(), b.len()));
    }
    for (x, y) in a.iter().zip(b) {
        if x == y { continue }
        // A picture's number for its text may be another.
        let same = |b: &Block| { let s = serde_json::to_string(b).unwrap(); let mut o = String::new(); let mut r = s.as_str(); while let Some(i) = r.find("\"story\":") { o.push_str(&r[..i + 8]); r = r[i + 8..].trim_start_matches(|c: char| c.is_ascii_digit()); } o + r };
        if same(x) == same(y) { continue }
        match (&**x, &**y) {
            (Block::Para(x), Block::Para(y)) => {
                // Neighbours that look the same are one run or two: the same text on the page.
                let (mut x, mut y) = (x.clone(), y.clone());
                (x.normalize(), y.normalize());
                if x == y { continue }
                let what = if x.text != y.text { format!("text {:?} {:?}", x.text, y.text) }
                    else if x.runs != y.runs { format!("runs {} {}", serde_json::to_string(&x.runs).unwrap(), serde_json::to_string(&y.runs).unwrap()) }
                    else if x.props != y.props { format!("props {} {}", serde_json::to_string(&x.props).unwrap(), serde_json::to_string(&y.props).unwrap()) }
                    else if x.mark != y.mark { format!("mark {} {}", serde_json::to_string(&x.mark).unwrap(), serde_json::to_string(&y.mark).unwrap()) }
                    else if x.objects != y.objects { x.objects.iter().zip(&y.objects).find(|(a,b)| a!=b).map_or("objects".into(), |(a,b)| format!("objects {} {}", serde_json::to_string(a).unwrap(), serde_json::to_string(b).unwrap())) } else { "section".into() };
                return Some(what);
            }
            (Block::Table(x), Block::Table(y)) => {
                for (r, s) in x.rows.iter().zip(&y.rows) { for (c, d) in r.cells.iter().zip(&s.cells) {
                    if let Some(w) = differs(&c.blocks, &d.blocks) { return Some(format!("cell: {w}")) }
                } }
                return Some("table".into());
            }
            _ => return Some("kind".into()),
        }
    }
    None
}

fn main() {
    let mut args = std::env::args().skip(1);
    let seed: u64 = args.next().unwrap().parse().unwrap();
    let out = args.next().unwrap();
    let (mut done, mut refused, mut wrong, mut files) = (0, 0, 0, 0);
    for file in args {
        let bytes = std::fs::read(&file).unwrap();
        let (Some(source), Ok(doc)) = (Source::open(&bytes), wordcraft_docx::read(&bytes)) else { continue };
        let mut paper = Paper { doc, source };
        let mut dice = Dice(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ bytes.len() as u64 | 1);
        files += 1;
        let mut log = Vec::new();
        for _ in 0..12 {
            let paths = paper.doc.para_paths(StoryRef::Body);
            let i = dice.roll(paths.len());
            let spot = |path: &wordcraft_doc::Path, dice: &mut Dice, paper: &Paper| {
                let p = paper.doc.para(StoryRef::Body, path).unwrap();
                Pos::new(StoryRef::Body, path.clone(), p.clamp(dice.roll(p.text.len() + 1)))
            };
            let a = spot(&paths[i], &mut dice, &paper);
            let same = spot(&paths[i], &mut dice, &paper);
            let next = spot(&paths[(i + 1 + dice.roll(3)).min(paths.len() - 1)], &mut dice, &paper);
            let text = ["x", "two words ", " राम & <b>", "a\tb\nc", "\"q\""][dice.roll(5)];
            let (what, got) = match dice.roll(6) {
                0 | 1 => ("type", paper.write(&a, &a, text)),
                2 => ("over", paper.write(&a, &same, text)),
                3 => ("out", paper.delete(&a, &same)),
                4 => ("split", paper.split(&a)),
                _ => ("far", paper.delete(&a, &next)),
            };
            log.push(format!("{what} {a:?} {same:?} {next:?} {text:?}"));
            if got.is_none() { refused += 1; println!("{file}: refused {}", log.join(" ;; ")); break }
            done += 1;
            let saved = paper.source.save().unwrap();
            let now = match wordcraft_docx::read(&saved) { Ok(d) => d, Err(e) => { wrong += 1; println!("{file}: {what}: unreadable {e}"); break } };
            if let Some(w) = differs(&paper.doc.body, &now.body) {
                wrong += 1;
                println!("{file}: {}: {}", log.last().unwrap(), w.chars().take(900).collect::<String>());
                break;
            }
        }
        if out != "-" {
            // What another program should find in it.
            let said = |doc: &wordcraft_doc::Document| doc.para_paths(StoryRef::Body).iter().filter_map(|p| doc.para(StoryRef::Body, p)).map(|p| {
                let mut at = 0; let mut s = String::new();
                for r in &p.runs { if r.props.del.is_none() { s.push_str(&p.text[at..at + r.len]); } at += r.len; }
                s.replace('\u{fffc}', "") }).collect::<Vec<_>>().join("\n");
            let name = file.rsplit('/').next().unwrap();
            std::fs::write(format!("{out}/{name}.txt"), said(&paper.doc)).unwrap();
            std::fs::write(format!("{out}/{name}.was.txt"), said(&wordcraft_docx::read(&bytes).unwrap())).unwrap();
            // Every other part is the same, byte for byte, and as it was packed.
            let (mut a, mut b) = (zip::ZipArchive::new(std::io::Cursor::new(&bytes)).unwrap(), zip::ZipArchive::new(std::io::Cursor::new(paper.source.save().unwrap())).unwrap());
            assert_eq!(a.len(), b.len());
            let mut changed = 0;
            for i in 0..a.len() {
                let mut read = |z: &mut dyn FnMut() -> (String, Vec<u8>)| z();
                let x = read(&mut || { let mut f = a.by_index_raw(i).unwrap(); let mut v = Vec::new(); std::io::Read::read_to_end(&mut f, &mut v).unwrap(); (f.name().unwrap().into_owned(), v) });
                let y = read(&mut || { let mut f = b.by_index_raw(i).unwrap(); let mut v = Vec::new(); std::io::Read::read_to_end(&mut f, &mut v).unwrap(); (f.name().unwrap().into_owned(), v) });
                assert_eq!(x.0, y.0);
                changed += u32::from(x.1 != y.1);
            }
            assert!(changed <= 1, "{file}: {changed} parts changed");
        }
        if out != "-" { std::fs::write(format!("{out}/{}", file.rsplit('/').next().unwrap()), paper.source.save().unwrap()).unwrap(); }
    }
    println!("{files} files, {done} changes, {refused} refused, {wrong} wrong");
}
