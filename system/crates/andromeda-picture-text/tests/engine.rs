//! The service with its real child over a set of test pages: how much is read wrong, and what it takes.
//!
//! Runs when `ANDROMEDA_PICTURE_TEXT_TEST_MODELS` (the published model folders, one per model, each with
//! `inference.onnx`), `..._PAGES` (pictures, each beside a `.json` with its truth) and `..._EVAL` (the scoring
//! script) are set. `..._LATIN_ONLY` leaves the downloads out, `..._TIMED` names pictures to time before the pages,
//! apart by colons. Predictions and costs stay in the target's temporary folder.

#![allow(clippy::unwrap_used, clippy::print_stderr)]

mod common;

use common::{Caller, Signal, World, folder, repository};
use serde_json::{Value, json};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Instant;

/// Each model's files and the published folder they come from.
const MODELS: [(&str, &str, &str); 7] = [
    ("latin", "detect.onnx", "PP-OCRv6_tiny_det_onnx"),
    ("latin", "fast.onnx", "PP-OCRv6_tiny_rec_onnx"),
    ("latin", "accurate.onnx", "latin_PP-OCRv5_mobile_rec_onnx"),
    ("latin", "turn.onnx", "PP-LCNet_x0_25_textline_ori_onnx"),
    ("chinese-japanese", "read.onnx", "PP-OCRv5_mobile_rec_onnx"),
    ("devanagari", "read.onnx", "devanagari_PP-OCRv5_mobile_rec_onnx"),
    ("cyrillic", "read.onnx", "cyrillic_PP-OCRv5_mobile_rec_onnx"),
];
/// The most wrong letters in a hundred, 0.3 over what the trial read.
const LIMITS: [(&str, f64); 4] = [("prices", 0.9), ("pl", 1.5), ("tr", 1.8), ("latin", 1.3)];
/// And of the downloaded readers: short words of them still pass as Latin, and more than that is a fault.
const DOWNLOADED_LIMITS: [(&str, f64); 4] = [("zh", 1.0), ("ja", 1.5), ("hi", 7.0), ("ru", 3.0)];

/// The service's folder with the shipped list, its dictionaries and the models.
fn install(models: &Path, latin_only: bool) -> tempfile::TempDir {
    let dir = folder();
    let shipped = dir.path().join("share/andromeda/picture-text");
    let data = repository().join("system/data");
    std::fs::copy(data.join("picture-text-models.toml"), shipped.join("models.toml")).unwrap();
    std::fs::create_dir_all(shipped.join("keys")).unwrap();
    for keys in std::fs::read_dir(data.join("picture-text/keys")).unwrap() {
        let keys = keys.unwrap();
        std::fs::copy(keys.path(), shipped.join("keys").join(keys.file_name())).unwrap();
    }
    for (model, file, from) in MODELS {
        let root = match model {
            "latin" => shipped.join(model),
            _ if latin_only => continue,
            _ => dir.path().join("data/andromeda/picture-text").join(model),
        };
        std::fs::create_dir_all(&root).unwrap();
        std::fs::copy(models.join(from).join("inference.onnx"), root.join(file)).unwrap();
    }
    dir
}

/// The most memory, in MB, that the process or a child of it has held.
fn peaks(service: u32) -> (u64, u64) {
    let peak = |pid: &str| {
        let status = std::fs::read_to_string(format!("/proc/{pid}/status")).unwrap_or_default();
        let line = status.lines().find_map(|l| l.strip_prefix("VmHWM:"));
        line.and_then(|l| l.split_whitespace().next()?.parse::<u64>().ok()).unwrap_or(0) / 1024
    };
    let tasks = std::fs::read_dir(format!("/proc/{service}/task")).unwrap();
    let children: String =
        tasks.filter_map(|t| std::fs::read_to_string(t.ok()?.path().join("children")).ok()).collect();
    (peak(&service.to_string()), children.split_whitespace().map(peak).max().unwrap_or(0))
}

fn points(corners: common::Corners) -> Value {
    let (ax, ay, bx, by, cx, cy, dx, dy) = corners;
    json!([[ax, ay], [bx, by], [cx, cy], [dx, dy]])
}

/// Reads one page and returns it as `eval.py` takes it.
async fn page(caller: &mut Caller, path: &Path) -> Value {
    let picture = image::open(path).unwrap().into_rgb8();
    let (width, height) = picture.dimensions();
    let started = Instant::now();
    let id = caller.read(picture.as_raw(), (width, height, width * 3), "rgb", &[]).await.unwrap();
    let mut lines: Vec<Value> = Vec::new();
    let mut found_ms = 0;
    let missing = loop {
        match caller.next().await {
            Signal::Found(of, found) if of == id => {
                found_ms = started.elapsed().as_millis();
                lines = found
                    .iter()
                    .map(|&(_, block, quad)| json!({"block": block, "quad": points(quad), "text": "", "words": []}))
                    .collect();
            }
            Signal::Lines(of, read) if of == id => {
                for (number, text, confidence, words) in read {
                    let words: Vec<Value> = words
                        .iter()
                        .map(
                            |&(from, to, quad)| json!({"text": text[from as usize..to as usize], "quad": points(quad)}),
                        )
                        .collect();
                    let line = &mut lines[number as usize];
                    (line["text"], line["confidence"], line["words"]) = (text.into(), confidence.into(), words.into());
                }
            }
            Signal::Ended(of, reason, names) if of == id => {
                assert_eq!(reason, "done", "{}", path.display());
                break names;
            }
            other => panic!("{other:?}"),
        }
    };
    let ended_ms = started.elapsed().as_millis();
    json!({"picture": path, "lines": lines, "missing": missing, "found_ms": found_ms, "ended_ms": ended_ms})
}

/// The wrong letters in a hundred of each group, as `eval.py` prints them.
fn score(eval: &Path, pages: &Path, predictions: &Path) -> Vec<(String, f64)> {
    let out = Command::new("python3").arg("-I").arg(eval).arg(pages).arg(predictions).output().unwrap();
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    let table = String::from_utf8(out.stdout).unwrap();
    eprintln!("{table}");
    let row = |line: &str| {
        let mut cells = line.split('\t');
        Some((cells.next()?.to_owned(), cells.nth(1)?.parse().ok()?))
    };
    table.lines().filter_map(row).collect()
}

#[tokio::test]
async fn the_test_pages_are_read_with_few_wrong_letters() {
    let set = |name: &str| std::env::var_os(format!("ANDROMEDA_PICTURE_TEXT_TEST_{name}")).map(PathBuf::from);
    let (Some(models), Some(pages), Some(eval)) = (set("MODELS"), set("PAGES"), set("EVAL")) else {
        eprintln!("skipped: ANDROMEDA_PICTURE_TEXT_TEST_MODELS, _PAGES and _EVAL are not all set");
        return;
    };
    let latin_only = set("LATIN_ONLY").is_some();
    let dir = install(&models, latin_only);
    let trusted = std::env::current_exe().unwrap().display().to_string();
    let args = ["--trust-binary", &trusted, "--limit", "600"].map(String::from);
    let world = World::start(dir, &args).await;
    let mut caller = Caller::new(&world).await;

    let mut truths: Vec<PathBuf> = std::fs::read_dir(&pages)
        .unwrap()
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|e| e == "json"))
        .collect();
    truths.sort();
    let (mut all, mut latin, mut costs) = (String::new(), String::new(), String::new());
    let service = world.service.0.id();
    let mut cost = |path: &Path, read: &Value| {
        let (own, child) = peaks(service);
        let count = read["lines"].as_array().unwrap().len();
        writeln!(
            costs,
            "{}\t{count} lines\tfound {} ms\tdone {} ms\tpeak MB service {own} child {child}\tmissing {}",
            path.file_name().unwrap().display(),
            read["found_ms"],
            read["ended_ms"],
            read["missing"]
        )
        .unwrap();
    };
    for path in set("TIMED").iter().flat_map(std::env::split_paths) {
        // Twice: the first read of a kind loads its model.
        for _ in 0..2 {
            let read = page(&mut caller, &path).await;
            cost(&path, &read);
        }
    }
    for truth in truths {
        let truth: Value = serde_json::from_str(&std::fs::read_to_string(&truth).unwrap()).unwrap();
        let path = pages.join(truth["file"].as_str().unwrap());
        let read = page(&mut caller, &path).await;
        cost(&path, &read);
        // The speed pictures have no truth to score against.
        if truth["group"] == "speed" {
            continue;
        }
        writeln!(all, "{read}").unwrap();
        if ["en", "de", "fr", "pl", "tr"].contains(&truth["lang"].as_str().unwrap()) {
            writeln!(latin, "{read}").unwrap();
        }
    }
    let out = Path::new(env!("CARGO_TARGET_TMPDIR"));
    let load = std::fs::read_to_string("/proc/loadavg").unwrap();
    std::fs::write(out.join("picture-text-costs.txt"), format!("load {load}{costs}")).unwrap();
    std::fs::write(out.join("picture-text-all.jsonl"), all).unwrap();
    std::fs::write(out.join("picture-text-latin.jsonl"), latin).unwrap();

    let groups = score(&eval, &pages, &out.join("picture-text-all.jsonl"));
    let latin = score(&eval, &pages, &out.join("picture-text-latin.jsonl"));
    let rate = |groups: &[(String, f64)], name: &str| groups.iter().find(|g| g.0 == name).unwrap().1;
    let downloaded: &[_] = if latin_only { &[] } else { &DOWNLOADED_LIMITS };
    for &(group, most) in LIMITS.iter().chain(downloaded) {
        let found = if group == "latin" { rate(&latin, "ALL") } else { rate(&groups, group) };
        assert!(found <= most, "{group}: {found} % of the letters wrong, at most {most}");
    }
}
