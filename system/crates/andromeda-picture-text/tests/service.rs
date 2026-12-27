//! The service with a stand-in for its child: who may call, the order of the lines, how ids end and the models.

#![allow(clippy::unwrap_used)]

mod common;

use common::{Caller, Models, NAME, PATIENCE, Signal, World, folder, memfd};
use rustix::fs::SealFlags;
use sha2::{Digest, Sha256};
use std::fmt::Write as _;
use std::io::{BufRead, BufReader, Write};
use std::net::TcpListener;
use std::path::Path;
use std::time::{Duration, Instant};

const WIDTH: u32 = 64;
/// What the first pixel byte tells the stand-in.
const READS: u8 = 0;
const CRASHES: u8 = 1;
const HANGS: u8 = 2;
const CYRILLIC: u8 = 3;
const GATED: u8 = 4;
const CYRILLIC_MODEL: &[u8] = b"cyrillic reader";

struct Setup {
    trusted: bool,
    idle: u64,
    limit: u64,
    /// Where the Cyrillic model downloads from, and whether it is here already.
    url: String,
    cyrillic: bool,
}

impl Default for Setup {
    fn default() -> Self {
        Self { trusted: true, idle: 600, limit: 600, url: String::new(), cyrillic: false }
    }
}

fn sha(content: &[u8]) -> String {
    Sha256::digest(content).iter().fold(String::new(), |mut text, byte| {
        write!(text, "{byte:02x}").unwrap();
        text
    })
}

fn entry(name: &str, included: bool, files: &[(&str, &[u8], &str)]) -> String {
    let mut entry = format!(
        "[[model]]\nname='{name}'\nscripts='{name}'\nincluded={included}\ntitle='{name}'\nlicence='test'\nauthor='someone'\n"
    );
    for (file, content, url) in files {
        let (size, sha) = (content.len(), sha(content));
        writeln!(entry, "[[model.file]]\nfile='{file}'\nsize={size}\nsha256='{sha}'\nurl='{url}'").unwrap();
    }
    entry
}

async fn world(setup: Setup) -> World {
    let dir = folder();
    let shipped = dir.path().join("share/andromeda/picture-text");
    std::fs::create_dir_all(shipped.join("latin")).unwrap();
    std::fs::write(shipped.join("latin/detect.onnx"), b"detector").unwrap();
    let list = entry("latin", true, &[("detect.onnx", b"detector", "")])
        + &entry("cyrillic", false, &[("read.onnx", CYRILLIC_MODEL, &setup.url)]);
    std::fs::write(shipped.join("models.toml"), list).unwrap();
    if setup.cyrillic {
        let model = dir.path().join("data/andromeda/picture-text/cyrillic");
        std::fs::create_dir_all(&model).unwrap();
        std::fs::write(model.join("read.onnx"), CYRILLIC_MODEL).unwrap();
    }
    let fake = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fakes/engine.py");
    let mut args = vec!["--engine".into(), fake.display().to_string()];
    args.extend(["--idle-exit".into(), setup.idle.to_string(), "--limit".into(), setup.limit.to_string()]);
    if setup.trusted {
        args.extend(["--trust-binary".into(), std::env::current_exe().unwrap().display().to_string()]);
    }
    World::start(dir, &args).await
}

/// A picture of `lines` lines that the stand-in treats as `how`.
async fn read(caller: &Caller, how: u8, lines: u32) -> u32 {
    let pixels = vec![how; (WIDTH * lines * 10 * 3) as usize];
    caller.read(&pixels, (WIDTH, lines * 10, WIDTH * 3), "rgb", &[]).await.unwrap()
}

/// The texts of the signals' lines by their numbers, and how the id ended.
fn told(signals: &[Signal]) -> (Vec<(u32, String)>, String, Vec<String>) {
    let mut texts = Vec::new();
    let mut ended = None;
    for signal in signals {
        match signal {
            Signal::Lines(_, lines) => texts.extend(lines.iter().map(|(number, text, ..)| (*number, text.clone()))),
            Signal::Ended(_, reason, missing) => ended = Some((reason.clone(), missing.clone())),
            _ => {}
        }
    }
    texts.sort();
    let (reason, missing) = ended.unwrap();
    (texts, reason, missing)
}

/// Waits until the stand-in was asked for what `wanted` picks.
async fn asked(world: &World, wanted: impl Fn(&[String]) -> bool) -> Vec<String> {
    let deadline = Instant::now() + PATIENCE;
    loop {
        let log = world.log();
        if wanted(&log) {
            return log;
        }
        assert!(Instant::now() < deadline, "{log:?}");
        tokio::time::sleep(Duration::from_millis(5)).await;
    }
}

fn error_name<T: std::fmt::Debug>(result: zbus::Result<T>) -> String {
    match result {
        Err(zbus::Error::MethodError(name, ..)) => name.to_string(),
        // A name of the bus's own comes back decoded.
        Err(zbus::Error::FDO(error)) => zbus::DBusError::name(error.as_ref()).to_string(),
        other => panic!("expected an error, got {other:?}"),
    }
}

fn refused(name: &str) -> String {
    format!("{NAME}.Error.{name}")
}

#[tokio::test]
async fn only_andromeda_programs_may_call() {
    let world = world(Setup { trusted: false, cyrillic: true, ..Setup::default() }).await;
    let caller = Caller::new(&world).await;
    let not_allowed = refused("NotAllowed");
    assert_eq!(error_name(caller.call::<_, Models>("Models", &()).await), not_allowed);
    assert_eq!(error_name(caller.read(&[0; 300], (10, 10, 30), "rgb", &[]).await), not_allowed);
    assert_eq!(error_name(caller.call::<_, ()>("Remove", &"cyrillic").await), not_allowed);
    assert_eq!(error_name(caller.call::<_, ()>("Stop", &1_u32).await), not_allowed);
    assert!(world.path("data/andromeda/picture-text/cyrillic/read.onnx").exists());
    assert!(world.log().is_empty());
}

#[tokio::test]
async fn a_picture_is_found_then_read_and_only_its_owner_hears_of_it() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let mut other = Caller::new(&world).await;
    // Rows padded past the width, and alpha that a picture of one colour keeps.
    let pixels = [[0, 0, 0, 255].repeat(WIDTH as usize), vec![9; 8]].concat().repeat(20);
    let id = caller.read(&pixels, (WIDTH, 20, WIDTH * 4 + 8), "rgba", &[]).await.unwrap();
    let Signal::Found(of, lines) = caller.next().await else { panic!("not Found first") };
    assert_eq!((of, lines.len()), (id, 2));
    let width = WIDTH as i32;
    assert_eq!(lines[1], (1, 0, (0, 10, width, 10, width, 18, 0, 18)));
    let signals = caller.ended(id).await;
    let (texts, reason, missing) = told(&signals);
    assert_eq!(texts, [(0, "alpha".into()), (1, "bravo".into())]);
    assert_eq!((reason.as_str(), missing.len()), ("done", 0));
    let Signal::Lines(_, first) = &signals[0] else { panic!("{signals:?}") };
    assert_eq!((first[0].2, first[0].3[0].0, first[0].3[0].1), (0.99, 0, 5));
    // The child got every pixel as blue, green and red, and forgot the picture.
    let log = asked(&world, |log| log.iter().any(|l| l.starts_with("close"))).await;
    assert_eq!(log[0], format!("picture {id} {WIDTH} 20 {} 0 0", WIDTH * 20 * 3));
    // Nothing follows Ended, and nothing reached the other caller.
    assert!(caller.within(Duration::from_millis(300)).await.is_none());
    assert!(other.within(Duration::from_millis(10)).await.is_none());
}

#[tokio::test]
async fn the_lines_of_the_last_focus_are_read_first() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let id = read(&caller, GATED, 20).await;
    caller.until(|s| matches!(s, Signal::Found(..))).await;
    // Four lines are with the child now; the rest follow the focus of the moment.
    asked(&world, |log| log.iter().any(|l| l.starts_with("read"))).await;
    for y in [50_i32, 150] {
        caller.call::<_, ()>("Focus", &(id, 0_i32, y, WIDTH, 50_u32)).await.unwrap();
    }
    std::fs::write(world.path("gate"), "").unwrap();
    let signals = caller.ended(id).await;
    assert_eq!(told(&signals).0.len(), 20);
    let read: Vec<u32> = world
        .log()
        .iter()
        .filter(|l| l.starts_with("read"))
        .map(|l| l.split(' ').nth(2).unwrap().parse().unwrap())
        .collect();
    let wanted: Vec<u32> = [0, 1, 2, 3].into_iter().chain(15..20).chain(4..15).collect();
    assert_eq!(read, wanted);
}

#[tokio::test]
async fn stop_ends_an_id_at_once_and_only_its_owner_can() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let other = Caller::new(&world).await;
    let id = read(&caller, GATED, 3).await;
    caller.until(|s| matches!(s, Signal::Found(..))).await;
    other.call::<_, ()>("Stop", &id).await.unwrap();
    assert!(caller.within(Duration::from_millis(100)).await.is_none());
    caller.call::<_, ()>("Stop", &id).await.unwrap();
    let Signal::Ended(of, reason, _) = caller.next().await else { panic!("not Ended") };
    assert_eq!((of, reason.as_str()), (id, "stopped"));
    // An id that has ended is no error.
    caller.call::<_, ()>("Stop", &id).await.unwrap();
    std::fs::write(world.path("gate"), "").unwrap();
    asked(&world, |log| log.contains(&format!("close {id}"))).await;
    // What the child still read for it goes nowhere.
    assert!(caller.within(Duration::from_millis(300)).await.is_none());
}

#[tokio::test]
async fn a_caller_has_four_pictures_at_once_and_its_bad_ones_are_refused() {
    let world = world(Setup::default()).await;
    let caller = Caller::new(&world).await;
    let other = Caller::new(&world).await;
    for _ in 0..4 {
        read(&caller, GATED, 2).await;
    }
    let small = vec![0; 300];
    assert_eq!(error_name(caller.read(&small, (10, 10, 30), "rgb", &[]).await), refused("Busy"));
    other.read(&small, (10, 10, 30), "rgb", &[]).await.unwrap();
    assert_eq!(error_name(other.read(&small, (10, 10, 30), "bgrx", &[]).await), refused("BadPicture"));
    assert_eq!(error_name(other.read(&small, (8000, 8001, 24000), "rgb", &[]).await), refused("TooLarge"));
    let open = memfd(&small, SealFlags::SHRINK);
    let body = (open, 10_u32, 10_u32, 30_u32, "rgb", Vec::<String>::new());
    assert_eq!(error_name(other.call::<_, u32>("Read", &body).await), refused("BadPicture"));
    let unknown = other.read(&small, (10, 10, 30), "rgb", &["klingon"]).await;
    assert_eq!(error_name(unknown), "org.freedesktop.DBus.Error.InvalidArgs");
}

#[tokio::test]
async fn a_child_that_crashes_fails_its_pictures_and_the_next_one_reads() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let held = read(&caller, GATED, 1).await;
    caller.until(|s| matches!(s, Signal::Found(..))).await;
    // The stand-in holds the first line, so it reaches the second picture's only once that line is out.
    let crashes = read(&caller, CRASHES, 1).await;
    std::fs::write(world.path("gate"), "").unwrap();
    let mut ends = Vec::new();
    while ends.len() < 2 {
        if let Signal::Ended(id, reason, _) = caller.next().await {
            ends.push((id, reason));
        }
    }
    assert!(ends.contains(&(crashes, "failed".into())), "{ends:?}");
    assert!(ends.iter().any(|(id, _)| *id == held), "{ends:?}");
    let next = read(&caller, READS, 1).await;
    assert_eq!(told(&caller.ended(next).await).1, "done");
}

#[tokio::test]
async fn a_picture_that_takes_too_long_fails() {
    let world = world(Setup { limit: 1, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let id = read(&caller, HANGS, 2).await;
    let started = Instant::now();
    assert_eq!(told(&caller.ended(id).await).1, "failed");
    assert!(started.elapsed() >= Duration::from_millis(900), "{:?}", started.elapsed());
    let next = read(&caller, READS, 1).await;
    assert_eq!(told(&caller.ended(next).await).1, "done");
}

#[tokio::test]
async fn a_caller_that_leaves_ends_its_ids_and_then_the_service_goes() {
    let mut world = world(Setup { idle: 1, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let id = read(&caller, GATED, 1).await;
    caller.until(|s| matches!(s, Signal::Found(..))).await;
    drop(caller);
    // The id ends while its line is still with the child.
    let deadline = Instant::now() + PATIENCE;
    loop {
        if let Some(status) = world.service.0.try_wait().unwrap() {
            assert!(status.success(), "{status}");
            break;
        }
        assert!(Instant::now() < deadline, "the service stayed with {id}");
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
}

#[tokio::test]
async fn a_script_without_its_model_is_reported_missing_and_read_once_it_is_there() {
    let server = serve(CYRILLIC_MODEL);
    let world = world(Setup { url: server, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let id = read(&caller, CYRILLIC, 1).await;
    let (texts, reason, missing) = told(&caller.ended(id).await);
    assert_eq!((texts, reason.as_str()), (vec![(0, String::new())], "done"));
    assert_eq!(missing, ["cyrillic"]);

    let states = |models: Models| models.into_iter().map(|m| (m.0, m.6)).collect::<Vec<_>>();
    let state = |name: &str, state: &str| (name.to_owned(), state.to_owned());
    let models = states(caller.call("Models", &()).await.unwrap());
    assert_eq!(models, [state("latin", "included"), state("cyrillic", "absent")]);
    caller.follow_models().await;
    caller.call::<_, ()>("Download", &"cyrillic").await.unwrap();
    let signals = caller.until(|s| matches!(s, Signal::ModelChanged(_, state, ..) if state == "ready")).await;
    let Some(Signal::ModelChanged(name, _, loaded, reason)) = signals.last() else { unreachable!() };
    assert_eq!((name.as_str(), *loaded, reason.as_str()), ("cyrillic", CYRILLIC_MODEL.len() as u64, ""));

    let id = read(&caller, CYRILLIC, 1).await;
    let (texts, _, missing) = told(&caller.ended(id).await);
    assert_eq!(texts, [(0, "Закрыть окно".into())]);
    assert!(missing.is_empty());

    // Asked for Latin only, its lines are left out and nothing is missing.
    let pixels = vec![CYRILLIC; (WIDTH * 10 * 3) as usize];
    let id = caller.read(&pixels, (WIDTH, 10, WIDTH * 3), "rgb", &["latin"]).await.unwrap();
    let (texts, _, missing) = told(&caller.ended(id).await);
    assert_eq!((texts, missing.len()), (vec![(0, String::new())], 0));

    assert_eq!(error_name(caller.call::<_, ()>("Remove", &"latin").await), refused("Included"));
    assert!(world.path("share/andromeda/picture-text/latin/detect.onnx").exists());
    caller.call::<_, ()>("Remove", &"cyrillic").await.unwrap();
    assert!(!world.path("data/andromeda/picture-text/cyrillic").exists());
}

/// Answers one request with `content`.
fn serve(content: &'static [u8]) -> String {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://{}/model", listener.local_addr().unwrap());
    std::thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut request = BufReader::new(stream.try_clone().unwrap());
        let mut header = String::new();
        while request.read_line(&mut header).unwrap() > 2 {
            header.clear();
        }
        write!(stream, "HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n", content.len()).unwrap();
        stream.write_all(content).unwrap();
    });
    url
}
