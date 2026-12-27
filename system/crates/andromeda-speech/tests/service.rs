//! The service on a private `dbus-daemon`, with stand-ins for `PipeWire`'s tools. With the real child and the trial
//! models (`ANDROMEDA_SPEECH_TEST_MODELS`), a sentence also goes through both engines.

#![allow(clippy::unwrap_used)]

use futures_util::StreamExt;
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::fmt::Write as _;
use std::io::{BufRead, BufReader, Write};
use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};
use zbus::message::Type;
use zbus::{Connection, MessageStream};

const NAME: &str = "org.andromeda.Speech1";
const PATH: &str = "/org/andromeda/Speech1";
/// Longer than any signal takes, on a busy machine too.
const PATIENCE: Duration = Duration::from_secs(30);

type Models = Vec<(String, String, String, String, String, String, u64, String, u64)>;

#[derive(Debug, PartialEq)]
enum Signal {
    Sentence(u32, u32, u32),
    Word(u32, u32, u32),
    Heard(u32, String, bool),
    Level(u32, f64),
    Ended(u32, String),
    ModelChanged(String, String, u64, String),
}

struct Daemon(Child);

impl Drop for Daemon {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// Dropped in this order: the processes end before their folder goes.
struct World {
    service: Daemon,
    _bus: Daemon,
    dir: tempfile::TempDir,
    address: String,
}

struct Setup<'a> {
    trusted: bool,
    idle: u64,
    real: Option<&'a Path>,
    graph: Value,
    /// With a voice for `ne` and `hi` that has no files.
    plain: bool,
    /// Models beside the two installed ones.
    remote: &'a [(&'a str, String, &'a [u8])],
}

impl Default for Setup<'_> {
    fn default() -> Self {
        Self {
            trusted: true,
            idle: 600,
            real: None,
            plain: false,
            graph: graph(&["Audio/Sink", "Audio/Source"]),
            remote: &[],
        }
    }
}

fn graph(classes: &[&str]) -> Value {
    let node = |(id, class): (usize, &&str)| {
        json!({"id": id, "type": "PipeWire:Interface:Node",
               "info": {"props": {"media.class": class, "node.name": format!("node-{id}")}}})
    };
    Value::Array(classes.iter().enumerate().map(node).collect())
}

fn sha(content: &[u8]) -> String {
    Sha256::digest(content).iter().fold(String::new(), |mut text, byte| {
        write!(text, "{byte:02x}").unwrap();
        text
    })
}

fn entry(name: &str, kind: &str, files: &[(&str, u64, String, String)]) -> String {
    let language = if kind == "listen" { "en fr" } else { "en" };
    let mut entry = format!(
        "[[model]]\nname='{name}'\nkind='{kind}'\nlanguage='{language}'\ntitle='{name}'\nlicence='test'\nauthor='someone'\n"
    );
    for (file, size, sha, url) in files {
        writeln!(entry, "[[model.file]]\nfile='{file}'\nsize={size}\nsha256='{sha}'\nurl='{url}'").unwrap();
    }
    entry
}

/// Puts a model in place and returns its list entry.
fn install(data: &Path, name: &str, kind: &str, files: &[(&str, Vec<u8>)]) -> String {
    let folder = data.join("andromeda/speech").join(name);
    std::fs::create_dir_all(&folder).unwrap();
    let files: Vec<_> = files
        .iter()
        .map(|(file, content)| {
            std::fs::write(folder.join(file), content).unwrap();
            (*file, content.len() as u64, sha(content), String::new())
        })
        .collect();
    entry(name, kind, &files)
}

fn fakes() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fakes")
}

async fn world(setup: Setup<'_>) -> World {
    // Not `/tmp`: the real models are large.
    let dir = tempfile::tempdir_in(env!("CARGO_TARGET_TMPDIR")).unwrap();
    let data = dir.path().join("data");
    let mut list = String::new();
    if let Some(models) = setup.real {
        let read = |path: &str| std::fs::read(models.join(path)).unwrap();
        list += &install(
            &data,
            "voice",
            "voice",
            &[
                ("model.onnx", read("voice-ljspeech/model.onnx")),
                ("config.json", read("voice-ljspeech/en_US-ljspeech-medium.onnx.json")),
            ],
        );
        list += &install(
            &data,
            "listen",
            "listen",
            &[("model.onnx", read("listen-480/int7pc.onnx")), ("tokens.txt", read("listen-480/tokens.txt"))],
        );
    } else {
        list += &install(&data, "voice", "voice", &[("model.onnx", b"voice".to_vec())]);
        list += &install(&data, "listen", "listen", &[("model.onnx", b"listen".to_vec())]);
    }
    for (name, url, content) in setup.remote {
        list += &entry(name, "voice", &[("model.onnx", content.len() as u64, sha(content), url.clone())]);
    }
    if setup.plain {
        list += &entry("plain", "voice", &[]).replace("language='en'", "language='ne hi'");
    }
    std::fs::create_dir_all(dir.path().join("share/andromeda/speech")).unwrap();
    std::fs::write(dir.path().join("share/andromeda/speech/models.toml"), list).unwrap();
    std::fs::write(dir.path().join("graph.json"), setup.graph.to_string()).unwrap();

    let mut bus = Command::new("dbus-daemon")
        .args(["--session", "--nofork", "--print-address=1"])
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut address = String::new();
    BufReader::new(bus.stdout.take().unwrap()).read_line(&mut address).unwrap();
    let address = address.trim().to_owned();

    let mut command = Command::new(env!("CARGO_BIN_EXE_andromeda-speech"));
    command.args(["--idle-exit", &setup.idle.to_string()]);
    if setup.trusted {
        command.arg("--trust-binary").arg(std::env::current_exe().unwrap());
    }
    if setup.real.is_none() {
        command.arg("--engine").arg(fakes().join("engine.py"));
    } else {
        command.env("FAKE_SPEED", "0");
    }
    let path = std::env::var_os("PATH").unwrap_or_default();
    let path = std::env::join_paths(std::iter::once(fakes()).chain(std::env::split_paths(&path))).unwrap();
    let service = command
        .env("DBUS_SESSION_BUS_ADDRESS", &address)
        .env("XDG_DATA_DIRS", dir.path().join("share"))
        .env("XDG_DATA_HOME", &data)
        .env("FAKE_DIR", dir.path())
        .env("PATH", path)
        .env("LANG", "en_US.UTF-8")
        .env_remove("LC_ALL")
        .env_remove("LC_MESSAGES")
        .spawn()
        .unwrap();
    let world = World { service: Daemon(service), _bus: Daemon(bus), dir, address };

    let conn = connect(&world).await;
    let dbus = zbus::fdo::DBusProxy::new(&conn).await.unwrap();
    let deadline = Instant::now() + PATIENCE;
    while !dbus.name_has_owner(NAME.try_into().unwrap()).await.unwrap() {
        assert!(Instant::now() < deadline, "the service did not start");
        tokio::time::sleep(Duration::from_millis(5)).await;
    }
    world
}

async fn connect(world: &World) -> Connection {
    zbus::connection::Builder::address(world.address.as_str()).build().await.unwrap()
}

struct Caller {
    conn: Connection,
    signals: MessageStream,
}

impl Caller {
    async fn new(world: &World) -> Self {
        let conn = connect(world).await;
        let signals = MessageStream::from(&conn);
        Self { conn, signals }
    }

    async fn call<B, R>(&self, method: &str, body: &B) -> zbus::Result<R>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
        R: serde::de::DeserializeOwned + zbus::zvariant::Type,
    {
        let reply = self.conn.call_method(Some(NAME), PATH, Some(NAME), method, body).await?;
        reply.body().deserialize()
    }

    async fn speak(&self, text: &str) -> u32 {
        self.call("Speak", &(text, "", 1.0_f64)).await.unwrap()
    }

    async fn listen(&self, source: &str) -> u32 {
        self.call("Listen", &(source, "")).await.unwrap()
    }

    /// The next signal of the service within `wait`.
    async fn within(&mut self, wait: Duration) -> Option<Signal> {
        let end = tokio::time::Instant::now() + wait;
        loop {
            let message = tokio::time::timeout_at(end, self.signals.next()).await.ok()??.unwrap();
            let header = message.header();
            if header.message_type() != Type::Signal || header.interface().is_none_or(|i| i.as_str() != NAME) {
                continue;
            }
            let body = message.body();
            return Some(match header.member().unwrap().as_str() {
                "Sentence" => {
                    let (id, start, end) = body.deserialize().unwrap();
                    Signal::Sentence(id, start, end)
                }
                "Word" => {
                    let (id, start, end) = body.deserialize().unwrap();
                    Signal::Word(id, start, end)
                }
                "Heard" => {
                    let (id, text, last) = body.deserialize().unwrap();
                    Signal::Heard(id, text, last)
                }
                "Level" => {
                    let (id, level) = body.deserialize().unwrap();
                    Signal::Level(id, level)
                }
                "Ended" => {
                    let (id, reason) = body.deserialize().unwrap();
                    Signal::Ended(id, reason)
                }
                "ModelChanged" => {
                    let (name, state, loaded, reason) = body.deserialize().unwrap();
                    Signal::ModelChanged(name, state, loaded, reason)
                }
                other => panic!("unknown signal {other}"),
            });
        }
    }

    async fn next(&mut self) -> Signal {
        self.within(PATIENCE).await.unwrap()
    }

    /// Signals up to and with the first that `last` picks.
    async fn until(&mut self, last: impl Fn(&Signal) -> bool) -> Vec<Signal> {
        let mut seen = Vec::new();
        loop {
            seen.push(self.next().await);
            if last(seen.last().unwrap()) {
                return seen;
            }
        }
    }

    async fn ended(&mut self, id: u32) -> Vec<Signal> {
        self.until(|s| matches!(s, Signal::Ended(of, _) if *of == id)).await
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

/// Twelve sentences of ten words: with the stand-in voice, about half a minute of sound.
fn long_text() -> String {
    "One two three four five six seven eight nine ten. ".repeat(33)
}

#[tokio::test]
async fn only_andromeda_programs_may_call() {
    let world = world(Setup { trusted: false, ..Setup::default() }).await;
    let caller = Caller::new(&world).await;
    let refused = "org.andromeda.Speech1.Error.NotAllowed";
    assert_eq!(error_name(caller.call::<_, Models>("Models", &()).await), refused);
    assert_eq!(error_name(caller.call::<_, u32>("Speak", &("text", "", 1.0_f64)).await), refused);
    assert_eq!(error_name(caller.call::<_, u32>("Listen", &("microphone", "")).await), refused);
    assert_eq!(error_name(caller.call::<_, ()>("Remove", &"voice").await), refused);
    assert!(world.dir.path().join("data/andromeda/speech/voice/model.onnx").exists());
}

#[tokio::test]
async fn a_language_without_a_recorded_voice_is_read_by_the_included_one() {
    let world = world(Setup { plain: true, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let models: Models = caller.call("Models", &()).await.unwrap();
    let plain = models.iter().find(|m| m.0 == "plain").unwrap();
    assert_eq!((plain.2.as_str(), plain.6, plain.7.as_str()), ("ne hi", 0, "included"));
    for (text, voice) in
        [("यो पुस्तकालय ठूलो छ।", ""), ("यह पुस्तकालय बड़ा है।", ""), ("It is open.", ""), ("पुस्तकालय", "plain:hi")]
    {
        let id: u32 = caller.call("Speak", &(text, voice, 1.0_f64)).await.unwrap();
        assert_eq!(caller.ended(id).await.last(), Some(&Signal::Ended(id, "done".into())));
    }
    let started = std::fs::read_to_string(world.dir.path().join("started")).unwrap();
    assert_eq!(started.lines().collect::<Vec<_>>(), ["plain ne", "plain hi", "voice", "plain hi"]);
    let refused = caller.call::<_, u32>("Speak", &("текст", "plain:ru", 1.0_f64)).await;
    assert_eq!(error_name(refused), "org.andromeda.Speech1.Error.NoModel");
    assert!(caller.call::<_, ()>("Remove", &"plain").await.is_err());
}

#[tokio::test]
async fn a_text_is_read_with_offsets_in_bytes_and_ends_done() {
    use Signal::{Ended, Sentence, Word};
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let text = "Grüße dich. Zwei Wörter hier!";
    let id = caller.speak(text).await;
    assert_eq!(
        caller.ended(id).await,
        [
            Sentence(id, 0, 13),
            Word(id, 0, 7),
            Word(id, 8, 12),
            Sentence(id, 14, 32),
            Word(id, 14, 18),
            Word(id, 19, 26),
            Word(id, 27, 31),
            Ended(id, "done".into()),
        ]
    );
    // Five words of 2000 samples, each sample two bytes.
    assert_eq!(std::fs::metadata(world.dir.path().join("played")).unwrap().len(), 20_000);
    let nothing = caller.speak(" … ").await;
    assert_eq!(caller.next().await, Ended(nothing, "done".into()));
}

#[tokio::test]
async fn an_id_answers_to_its_owner_alone_and_a_new_text_replaces_it() {
    let world = world(Setup::default()).await;
    let mut first = Caller::new(&world).await;
    let mut second = Caller::new(&world).await;
    let id = first.speak(&long_text()).await;
    first.until(|s| matches!(s, Signal::Word(..))).await;
    for method in ["Stop", "Pause"] {
        second.call::<_, ()>(method, &id).await.unwrap();
    }
    second.call::<_, ()>("Skip", &(id, 5_i32)).await.unwrap();
    // Still the first sentences, still going, and none of it told to the other caller.
    for _ in 0..12 {
        assert!(matches!(first.next().await, Signal::Word(..) | Signal::Sentence(_, 0..=200, _)));
    }
    assert_eq!(second.within(Duration::from_millis(100)).await, None);

    let other = second.speak("Now mine.").await;
    assert_eq!(first.ended(id).await.pop(), Some(Signal::Ended(id, "replaced".into())));
    assert_eq!(second.ended(other).await.pop(), Some(Signal::Ended(other, "done".into())));

    let stopped = first.speak(&long_text()).await;
    first.call::<_, ()>("Stop", &stopped).await.unwrap();
    assert_eq!(first.ended(stopped).await.pop(), Some(Signal::Ended(stopped, "stopped".into())));
    // An id that ended is no error.
    first.call::<_, ()>("Stop", &stopped).await.unwrap();
}

#[tokio::test]
async fn pause_holds_the_reading_and_skip_moves_by_sentences() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let id = caller.speak(&long_text()).await;
    let sentence = |n: u32| Signal::Sentence(id, n * 50, n * 50 + 49);
    assert_eq!(caller.next().await, sentence(0));
    caller.call::<_, ()>("Pause", &id).await.unwrap();
    // What was on its way arrives; then nothing does, though a word is due every tenth of a second.
    while caller.within(Duration::from_millis(500)).await.is_some() {}
    assert_eq!(caller.within(Duration::from_secs(1)).await, None);

    caller.call::<_, ()>("Skip", &(id, 3_i32)).await.unwrap();
    assert_eq!(caller.next().await, sentence(3));
    caller.call::<_, ()>("Skip", &(id, -1_i32)).await.unwrap();
    assert_eq!(caller.next().await, sentence(2));
    assert_eq!(caller.within(Duration::from_millis(300)).await, None);
    caller.call::<_, ()>("Resume", &id).await.unwrap();
    assert_eq!(caller.next().await, Signal::Word(id, 100, 103));
    caller.call::<_, ()>("SetRate", &(id, 2.0_f64)).await.unwrap();
    caller.call::<_, ()>("Skip", &(id, 100_i32)).await.unwrap();
    assert_eq!(caller.ended(id).await.pop(), Some(Signal::Ended(id, "done".into())));
}

#[tokio::test]
async fn a_text_ends_at_once_while_its_voice_loads() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let loading = world.dir.path().join("loading");
    std::fs::write(&loading, "").unwrap();
    let ended = |id, reason: &str| vec![Signal::Ended(id, reason.into())];

    let stopped = caller.speak(&long_text()).await;
    caller.call::<_, ()>("Stop", &stopped).await.unwrap();
    assert_eq!(caller.ended(stopped).await, ended(stopped, "stopped"));
    let replaced = caller.speak(&long_text()).await;
    let last = caller.speak("One. Two. Three.").await;
    assert_eq!(caller.ended(replaced).await, ended(replaced, "replaced"));

    // What was told while the voice loaded counts, and the voice that loaded all along is used.
    caller.call::<_, ()>("Skip", &(last, 2_i32)).await.unwrap();
    std::fs::remove_file(loading).unwrap();
    let told = caller.ended(last).await;
    assert_eq!(told.last(), Some(&Signal::Ended(last, "done".into())));
    assert!(!told.contains(&Signal::Word(last, 5, 8)), "the second sentence was read: {told:?}");
    assert_eq!(std::fs::read_to_string(world.dir.path().join("started")).unwrap(), "voice\n");
}

#[tokio::test]
async fn a_caller_that_leaves_ends_its_ids_and_then_the_service_goes() {
    let mut world = world(Setup { idle: 1, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    caller.speak(&long_text()).await;
    caller.listen("microphone").await;
    caller.until(|s| matches!(s, Signal::Word(..))).await;
    let left = Instant::now();
    drop(caller.signals);
    caller.conn.close().await.unwrap();
    loop {
        if let Some(status) = world.service.0.try_wait().unwrap() {
            assert!(status.success());
            break;
        }
        // Reading to its end would take half a minute, and listening never ends by itself.
        assert!(left.elapsed() < Duration::from_secs(10), "an id outlived its caller");
        tokio::time::sleep(Duration::from_millis(10)).await;
    }
}

#[tokio::test]
async fn what_is_heard_is_told_until_stopped() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let id = caller.listen("microphone").await;
    let mut seen = caller.until(|s| matches!(s, Signal::Heard(_, text, false) if text == " three")).await;
    assert!(seen.contains(&Signal::Level(id, 0.5)));
    caller.call::<_, ()>("Stop", &id).await.unwrap();
    seen.extend(caller.ended(id).await);
    assert_eq!(seen.pop(), Some(Signal::Ended(id, "stopped".into())));
    let finals: String = seen
        .iter()
        .filter_map(|s| match s {
            Signal::Heard(of, text, true) if *of == id => Some(text.as_str()),
            _ => None,
        })
        .collect();
    assert_eq!(finals, "one two three");
}

#[tokio::test]
async fn the_computer_is_linked_to_and_a_source_that_goes_ends_the_listening() {
    let mut nodes = graph(&["Audio/Sink", "Stream/Output/Audio"]);
    nodes.as_array_mut().unwrap().push(json!({"id": 7, "type": "PipeWire:Interface:Port",
        "info": {"direction": "output", "props": {"node.id": 1, "audio.channel": "MONO"}}}));
    let world = world(Setup { graph: nodes, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let microphone = caller.call::<_, u32>("Listen", &("microphone", "")).await;
    assert_eq!(error_name(microphone), "org.andromeda.Speech1.Error.NoSource");

    let id = caller.listen("computer").await;
    let links = world.dir.path().join("links");
    let deadline = Instant::now() + PATIENCE;
    let mut linked = Vec::new();
    while linked != ["7 101", "7 102"] {
        assert!(Instant::now() < deadline, "linked {linked:?}");
        tokio::time::sleep(Duration::from_millis(10)).await;
        let text = std::fs::read_to_string(&links).unwrap_or_default();
        linked = text.lines().map(str::to_owned).collect();
        linked.sort();
        linked.dedup();
    }
    std::fs::write(world.dir.path().join("change.tmp"), r#"[{"id": 0, "info": null}]"#).unwrap();
    std::fs::rename(world.dir.path().join("change.tmp"), world.dir.path().join("change.json")).unwrap();
    assert_eq!(caller.ended(id).await.pop(), Some(Signal::Ended(id, "no-source".into())));
}

#[tokio::test]
async fn each_source_has_one_listening_and_both_share_the_model() {
    let world = world(Setup::default()).await;
    let mut caller = Caller::new(&world).await;
    let computer = caller.listen("computer").await;
    let first = caller.listen("microphone").await;
    let heard = |id| move |s: &Signal| matches!(s, Signal::Heard(of, ..) if *of == id);
    caller.until(heard(first)).await;
    let second = caller.listen("microphone").await;
    assert_eq!(caller.ended(first).await.pop(), Some(Signal::Ended(first, "replaced".into())));
    caller.until(heard(second)).await;
    // The computer's listening holds the model all along, so one load serves all three.
    caller.call::<_, ()>("Stop", &computer).await.unwrap();
    assert_eq!(caller.ended(computer).await.pop(), Some(Signal::Ended(computer, "stopped".into())));
    let started = std::fs::read_to_string(world.dir.path().join("started")).unwrap();
    assert_eq!(started.lines().collect::<Vec<_>>(), ["listen"]);
}

/// Answers `count` requests with `content`.
fn serve(content: &'static [u8], count: usize) -> String {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://{}/model", listener.local_addr().unwrap());
    std::thread::spawn(move || {
        for stream in listener.incoming().take(count) {
            let mut stream = stream.unwrap();
            let mut request = BufReader::new(stream.try_clone().unwrap());
            let mut line = String::new();
            while request.read_line(&mut line).unwrap() > 2 {
                line.clear();
            }
            write!(stream, "HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n", content.len()).unwrap();
            stream.write_all(content).unwrap();
        }
    });
    url
}

#[tokio::test]
async fn a_model_is_downloaded_listed_and_removed() {
    let remote =
        [("remote", serve(b"a voice", 1), &b"a voice"[..]), ("damaged", serve(b"a voise", 1), &b"a voice"[..])];
    let world = world(Setup { remote: &remote, ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let rule = "type='signal',interface='org.andromeda.Speech1',member='ModelChanged'";
    let dbus = zbus::fdo::DBusProxy::new(&caller.conn).await.unwrap();
    dbus.add_match_rule(rule.try_into().unwrap()).await.unwrap();

    let state = async |caller: &Caller, name: &str| {
        let models: Models = caller.call("Models", &()).await.unwrap();
        let model = models.into_iter().find(|m| m.0 == name).unwrap();
        (model.7, model.8)
    };
    let changed = |name: &str, state: &str, loaded, reason: &str| {
        Signal::ModelChanged(name.into(), state.into(), loaded, reason.into())
    };
    let settled = |s: &Signal| matches!(s, Signal::ModelChanged(_, state, ..) if state != "loading");

    assert_eq!(state(&caller, "remote").await, ("absent".into(), 0));
    caller.call::<_, ()>("Download", &"remote").await.unwrap();
    assert_eq!(caller.until(settled).await.pop(), Some(changed("remote", "ready", 7, "")));
    assert_eq!(state(&caller, "remote").await, ("ready".into(), 7));

    caller.call::<_, ()>("Download", &"damaged").await.unwrap();
    assert_eq!(caller.until(settled).await.pop(), Some(changed("damaged", "absent", 0, "checksum")));

    caller.call::<_, ()>("Remove", &"remote").await.unwrap();
    assert_eq!(caller.until(settled).await.pop(), Some(changed("remote", "absent", 0, "")));
    assert_eq!(state(&caller, "remote").await, ("absent".into(), 0));

    let unknown = caller.call::<_, ()>("Download", &"nothing").await;
    assert_eq!(error_name(unknown), "org.freedesktop.DBus.Error.InvalidArgs");
}

#[tokio::test]
async fn what_cannot_be_done_is_an_error_with_its_name() {
    let world = world(Setup::default()).await;
    let caller = Caller::new(&world).await;
    let speak = async |text: &str, voice: &str, rate: f64| {
        error_name(caller.call::<_, u32>("Speak", &(text, voice, rate)).await)
    };
    let invalid = "org.freedesktop.DBus.Error.InvalidArgs";
    assert_eq!(speak(&"é".repeat(100_001), "", 1.0).await, "org.andromeda.Speech1.Error.TooLong");
    assert_eq!(speak("text", "other", 1.0).await, "org.andromeda.Speech1.Error.NoModel");
    assert_eq!(speak("text", "", 3.5).await, invalid);
    assert_eq!(speak("text", "", f64::NAN).await, invalid);
    assert_eq!(error_name(caller.call::<_, u32>("Listen", &("speakers", "")).await), invalid);
    let german = caller.call::<_, u32>("Listen", &("microphone", "de")).await;
    assert_eq!(error_name(german), "org.andromeda.Speech1.Error.NoModel");
    // The listed model knows "en" and "fr".
    caller.call::<_, u32>("Listen", &("microphone", "fr-CA")).await.unwrap();
    // A file that is not the listed one is found at its first use.
    let file = world.dir.path().join("data/andromeda/speech/voice/model.onnx");
    std::fs::write(file, b"VOICE").unwrap();
    assert_eq!(speak("text", "", 1.0).await, "org.andromeda.Speech1.Error.NoModel");
    let models: Models = caller.call("Models", &()).await.unwrap();
    assert_eq!((models[0].0.as_str(), models[0].7.as_str()), ("voice", "broken"));
    assert_eq!((models[0].4.as_str(), models[0].5.as_str()), ("test", "someone"));
}

#[tokio::test]
async fn a_spoken_sentence_is_heard_again() {
    let Some(models) = std::env::var_os("ANDROMEDA_SPEECH_TEST_MODELS").map(PathBuf::from) else {
        eprintln!("skipped: ANDROMEDA_SPEECH_TEST_MODELS is not set");
        return;
    };
    let world = world(Setup { real: Some(&models), ..Setup::default() }).await;
    let mut caller = Caller::new(&world).await;
    let text = "The quick brown fox jumps over the lazy dog. She sells sea shells by the sea shore.";
    let id = caller.speak(text).await;
    let seen = caller.ended(id).await;
    let words: Vec<&str> = seen
        .iter()
        .filter_map(|s| match s {
            Signal::Word(_, start, end) => Some(&text[*start as usize..*end as usize]),
            _ => None,
        })
        .collect();
    let written: Vec<&str> = text.split([' ', '.']).filter(|w| !w.is_empty()).collect();
    assert_eq!(words, written);
    assert_eq!(seen.last(), Some(&Signal::Ended(id, "done".into())));

    // The voice's 22050 Hz sound, as a microphone at 16 kHz gives it.
    let spoken = std::fs::read(world.dir.path().join("played")).unwrap();
    let spoken: Vec<f32> = spoken.as_chunks::<2>().0.iter().map(|&b| f32::from(i16::from_le_bytes(b))).collect();
    assert!(spoken.len() > 3 * 22_050, "{} samples", spoken.len());
    let length = spoken.len() * 16_000 / 22_050;
    let heard: Vec<u8> = (0..length)
        .flat_map(|i| {
            let at = i as f64 * 22_050.0 / 16_000.0;
            let (first, share) = (at as usize, at.fract() as f32);
            let next = spoken.get(first + 1).copied().unwrap_or(0.0);
            ((spoken[first] * (1.0 - share) + next * share) as i16).to_le_bytes()
        })
        .collect();
    std::fs::write(world.dir.path().join("record.raw"), heard).unwrap();

    let id = caller.listen("microphone").await;
    let mut told = String::new();
    while !told.contains("sea shore") {
        if let Signal::Heard(_, part, true) = caller.next().await {
            told += &part;
        }
    }
    caller.call::<_, ()>("Stop", &id).await.unwrap();
    caller.ended(id).await;
    for words in ["quick brown fox", "lazy dog", "sells sea shells"] {
        assert!(told.contains(words), "{told:?}");
    }
}
