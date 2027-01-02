//! values OUT-FILE FILE: what every formula gives when all is calculated anew, a line for each, to hold against what Excel saved.

use gridcraft_core::Value;
use std::{fmt::Write, time::Instant};

fn clean(text: &str) -> String {
    text.replace('\\', "\\\\").replace('\n', "\\n").replace('\r', "\\r").replace('\t', "\\t")
}

fn run() {
    let mut args = std::env::args().skip(1);
    let (mode, file, out) = (args.next().unwrap(), args.next().unwrap(), args.next().unwrap());
    let bytes = std::fs::read(file).unwrap();
    let start = Instant::now();
    let (mut book, _) = match {
        use gridcraft_xlsx::{Format, read_ods, read_xls, read_xlsb, read_xlsx, sniff};
        match sniff(&bytes) {
            Format::Xls => read_xls(&bytes),
            Format::Xlsb => read_xlsb(&bytes),
            Format::Ods => read_ods(&bytes),
            _ => read_xlsx(&bytes),
        }
    } {
        Ok(read) => read,
        Err(e) => {
            println!("refused {e:?}");
            std::process::exit(3);
        }
    };
    let open = start.elapsed().as_micros();
    let start = Instant::now();
    if mode == "save" {
        let saved = gridcraft_xlsx::write_xlsx(&book).unwrap();
        println!("ok open {open} save {}", start.elapsed().as_micros());
        std::fs::write(out, saved).unwrap();
        return;
    }
    if mode == "calc" {
        gridcraft_calc::Calc::new().recalc_all_with_saved_unavailable(&mut book);
    }
    let calc = start.elapsed().as_micros();
    let mut text = String::new();
    for sheet in &book.sheets {
        for (at, cell) in sheet.cells.iter() {
            if cell.formula.is_none() {
                continue;
            }
            let (kind, value) = match &cell.value {
                Value::Empty => ('-', String::new()),
                Value::Number(n) => ('n', format!("{n:?}")),
                Value::Text(s) => ('s', clean(s)),
                Value::Bool(b) => ('b', u8::from(*b).to_string()),
                Value::Error(e) => ('e', e.as_str().to_owned()),
                Value::Array(_) => ('a', String::new()),
            };
            let said = if mode == "saved" { format!("\t{}", clean(&cell.bar_text())) } else { String::new() };
            writeln!(text, "{}\t{}\t{kind}\t{value}{said}", clean(&sheet.name), at.a1()).unwrap();
        }
    }
    std::fs::write(out, text).unwrap();
    println!("ok open {open} calc {calc}");
}

fn main() {
    let done = std::thread::Builder::new().stack_size(64 << 20).spawn(run).unwrap().join();
    std::process::exit(i32::from(done.is_err()) * 101);
}
