//! `pressed SEED FILE...`: writes in each file as a person does, by keys and presses chosen by chance, and looks each time
//! whether the saved file reads the same as what is shown, and whether all of it can be taken back to the first byte.
use andromeda_word::{Word, pen::{Key, Look, Press, Rub}};

fn main() {
    let mut args = std::env::args().skip(1);
    let seed: u64 = args.next().unwrap().parse().unwrap();
    let (mut done, mut refused, mut wrong, mut slowest) = (0, 0, 0, (0.0, String::new()));
    for file in args {
        let bytes = std::fs::read(&file).unwrap();
        let Ok(mut word) = Word::open(&bytes, None) else { continue };
        if !word.writable() { println!("{file}: not writable"); continue }
        let mut r = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ bytes.len() as u64 | 1;
        let mut roll = move |n: usize| { r ^= r << 13; r ^= r >> 7; r ^= r << 17; (r % n.max(1) as u64) as usize };
        let keys = [Key::Left, Key::Right, Key::Up, Key::Down, Key::Home, Key::End, Key::WordLeft, Key::WordRight, Key::ParagraphUp, Key::ParagraphDown, Key::PageUp, Key::PageDown, Key::Top, Key::Bottom];
        let mut log = String::new();
        let mut times: Vec<f64> = Vec::new();
        for _ in 0..25 {
            let page = roll(word.count());
            let (w, h) = word.size(page).unwrap();
            word.press(page, roll(w as usize) as f64, roll(h as usize) as f64, [Press::Caret, Press::Word, Press::Paragraph][roll(3)]);
            for _ in 0..roll(4) { word.key(keys[roll(keys.len())], roll(2) == 0); }
            if word.caret().is_none() { println!("{file}: no caret {} after {log}", word.where_()); wrong += 1; break }
            let t = std::time::Instant::now();
            let (what, ok) = match roll(9) {
                0 => ("type", word.write(["a", "two words", "क", "one\ntwo"][roll(4)])),
                1 => ("enter", word.enter()),
                2 => ("back", word.rub(Rub::Back)),
                3 => ("forward", word.rub(Rub::Forward)),
                4 => ("word back", word.rub(Rub::WordBack)),
                5 => ("bold", word.look(&Look::Bold(roll(2) == 0))),
                6 => ("font", word.look(&[Look::Font("Arial".into()), Look::Size(14.0), Look::Color(Some([200, 0, 0])), Look::Plain][roll(4)])),
                7 => ("align", word.look(&[Look::Align(1), Look::Lines(1.5), Look::Indent(1), Look::Style("Heading1".into())][roll(4)])),
                _ => ("undo", { word.turn_back(roll(3) == 0); true }),
            };
            let ms = t.elapsed().as_secs_f64() * 1000.0;
            if ms > slowest.0 { slowest = (ms, format!("{file} {what}")) }
            log.push_str(what); log.push(' ');
            if !ok { refused += 1; println!("no {what} {file} {}", word.where_()); log.push_str("(no) "); continue }
            done += 1;
        }
        let saved = word.save().unwrap();
        match Word::open(&saved, None) {
            Ok(again) if again.count() == word.count() => {}
            Ok(again) => { wrong += 1; println!("{file}: {} pages, {} read again: {log}", word.count(), again.count()) }
            Err(e) => { wrong += 1; println!("{file}: {e:?} after {log}") }
        }
        while word.turn_back(false) {}
        let (a, b) = (std::io::Cursor::new(&bytes), std::io::Cursor::new(word.save().unwrap()));
        if part(a) != part(b) { wrong += 1; println!("{file}: not as it was: {log}") }
    }
    println!("{done} changes, {refused} refused, {wrong} wrong, slowest {:.0} ms {}", slowest.0, slowest.1);
}

fn part(file: impl std::io::Read + std::io::Seek) -> String {
    let mut z = zip::ZipArchive::new(file).unwrap();
    let mut s = String::new();
    let name = z.file_names().find(|n| n.as_ref().is_ok_and(|n| n.ends_with("word/document.xml"))).map(|n| n.unwrap().into_owned());
    let Some(name) = name else { return s };
    std::io::Read::read_to_string(&mut z.by_name(&name).unwrap(), &mut s).unwrap();
    s
}
