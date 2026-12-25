//! The service on a private `dbus-daemon`, and a caller of it.

#![allow(dead_code, clippy::unwrap_used, clippy::missing_panics_doc)]

use futures_util::StreamExt;
use rustix::fs::{MemfdFlags, SealFlags, fcntl_add_seals, memfd_create};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};
use zbus::message::Type;
use zbus::{Connection, MessageStream, OwnedFd};

pub const NAME: &str = "org.andromeda.PictureText1";
const PATH: &str = "/org/andromeda/PictureText1";
/// Longer than any signal takes, on a busy machine too.
pub const PATIENCE: Duration = Duration::from_secs(60);

pub type Corners = (i32, i32, i32, i32, i32, i32, i32, i32);
pub type Line = (u32, String, f64, Vec<(u32, u32, Corners)>);
pub type Models = Vec<(String, String, String, String, String, u64, String, u64)>;

#[derive(Debug)]
pub enum Signal {
    Found(u32, Vec<(u32, u32, Corners)>),
    Lines(u32, Vec<Line>),
    Ended(u32, String, Vec<String>),
    ModelChanged(String, String, u64, String),
}

pub struct Daemon(pub Child);

impl Drop for Daemon {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// Dropped in this order: the processes end before their folder goes.
pub struct World {
    pub service: Daemon,
    _bus: Daemon,
    pub dir: tempfile::TempDir,
    address: String,
}

impl World {
    /// Starts the service with the list and the files that `dir` holds under `share` and `data`.
    pub async fn start(dir: tempfile::TempDir, args: &[String]) -> Self {
        let mut bus = Command::new("dbus-daemon")
            .args(["--session", "--nofork", "--print-address=1"])
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut address = String::new();
        BufReader::new(bus.stdout.take().unwrap()).read_line(&mut address).unwrap();
        let address = address.trim().to_owned();
        let service = Command::new(env!("CARGO_BIN_EXE_andromeda-picture-text"))
            .args(args)
            .env("DBUS_SESSION_BUS_ADDRESS", &address)
            .env("XDG_DATA_DIRS", dir.path().join("share"))
            .env("XDG_DATA_HOME", dir.path().join("data"))
            .env("FAKE_DIR", dir.path())
            .spawn()
            .unwrap();
        let world = World { service: Daemon(service), _bus: Daemon(bus), dir, address };

        let conn = world.connect().await;
        let dbus = zbus::fdo::DBusProxy::new(&conn).await.unwrap();
        let deadline = Instant::now() + PATIENCE;
        while !dbus.name_has_owner(NAME.try_into().unwrap()).await.unwrap() {
            assert!(Instant::now() < deadline, "the service did not start");
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        world
    }

    async fn connect(&self) -> Connection {
        zbus::connection::Builder::address(self.address.as_str()).build().await.unwrap()
    }

    pub fn path(&self, name: &str) -> PathBuf {
        self.dir.path().join(name)
    }

    /// What the stand-in child was asked for.
    pub fn log(&self) -> Vec<String> {
        let log = std::fs::read_to_string(self.path("log")).unwrap_or_default();
        log.lines().map(str::to_owned).collect()
    }
}

/// The folder a test's service finds its list and models in.
pub fn folder() -> tempfile::TempDir {
    // Not `/tmp`: the real models are large.
    let dir = tempfile::tempdir_in(env!("CARGO_TARGET_TMPDIR")).unwrap();
    std::fs::create_dir_all(dir.path().join("share/andromeda/picture-text")).unwrap();
    dir
}

pub fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

/// A memfd with `content`, sealed with `seals`.
pub fn memfd(content: &[u8], seals: SealFlags) -> OwnedFd {
    let fd = memfd_create("test-picture", MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING).unwrap();
    let mut file = std::fs::File::from(fd);
    file.write_all(content).unwrap();
    let fd = std::os::fd::OwnedFd::from(file);
    fcntl_add_seals(&fd, seals).unwrap();
    fd.into()
}

pub struct Caller {
    conn: Connection,
    signals: MessageStream,
}

impl Caller {
    pub async fn new(world: &World) -> Self {
        let conn = world.connect().await;
        let signals = MessageStream::from(&conn);
        Self { conn, signals }
    }

    pub async fn call<B, R>(&self, method: &str, body: &B) -> zbus::Result<R>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
        R: serde::de::DeserializeOwned + zbus::zvariant::Type,
    {
        let reply = self.conn.call_method(Some(NAME), PATH, Some(NAME), method, body).await?;
        reply.body().deserialize()
    }

    /// Asks the bus for `ModelChanged`, which goes to whoever does.
    pub async fn follow_models(&self) {
        let rule = format!("type='signal',interface='{NAME}',member='ModelChanged'");
        let dbus = zbus::fdo::DBusProxy::new(&self.conn).await.unwrap();
        dbus.add_match_rule(rule.as_str().try_into().unwrap()).await.unwrap();
    }

    /// Hands over `pixels` in `format`, rows of `stride` bytes.
    pub async fn read(
        &self,
        pixels: &[u8],
        (width, height, stride): (u32, u32, u32),
        format: &str,
        scripts: &[&str],
    ) -> zbus::Result<u32> {
        let fd = memfd(pixels, SealFlags::WRITE | SealFlags::SHRINK);
        self.call("Read", &(fd, width, height, stride, format, scripts)).await
    }

    /// The next signal of the service within `wait`.
    pub async fn within(&mut self, wait: Duration) -> Option<Signal> {
        let end = tokio::time::Instant::now() + wait;
        loop {
            let message = tokio::time::timeout_at(end, self.signals.next()).await.ok()??.unwrap();
            let header = message.header();
            if header.message_type() != Type::Signal || header.interface().is_none_or(|i| i.as_str() != NAME) {
                continue;
            }
            let body = message.body();
            return Some(match header.member().unwrap().as_str() {
                "Found" => {
                    let (id, lines) = body.deserialize().unwrap();
                    Signal::Found(id, lines)
                }
                "Lines" => {
                    let (id, lines) = body.deserialize().unwrap();
                    Signal::Lines(id, lines)
                }
                "Ended" => {
                    let (id, reason, missing) = body.deserialize().unwrap();
                    Signal::Ended(id, reason, missing)
                }
                "ModelChanged" => {
                    let (name, state, loaded, reason) = body.deserialize().unwrap();
                    Signal::ModelChanged(name, state, loaded, reason)
                }
                other => panic!("unknown signal {other}"),
            });
        }
    }

    pub async fn next(&mut self) -> Signal {
        self.within(PATIENCE).await.unwrap()
    }

    /// Signals up to and with the first that `last` picks.
    pub async fn until(&mut self, last: impl Fn(&Signal) -> bool) -> Vec<Signal> {
        let mut seen = Vec::new();
        loop {
            seen.push(self.next().await);
            if last(seen.last().unwrap()) {
                return seen;
            }
        }
    }

    pub async fn ended(&mut self, id: u32) -> Vec<Signal> {
        self.until(|s| matches!(s, Signal::Ended(of, ..) if *of == id)).await
    }
}
