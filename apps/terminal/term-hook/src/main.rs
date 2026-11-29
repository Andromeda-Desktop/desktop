//! Agent hook for every event (Claude: /etc/claude-code/managed-settings.d/50-andromeda.json; others `--agent`). It
//! posts the event to the chat of the Andromeda Terminal session it runs in (ANDROMEDA_TERM_SESSION) and, for a
//! PermissionRequest, waits for a viewer's answer. Outside a session, or with no ptyd, it does nothing.
//! With `--agent opencode` it runs for the plugin's life: NDJSON events on stdin, ask replies on stdout.
//! `install|uninstall|status codex|agy|opencode` adds our hook to the agent's user config or takes it out.
use andromeda_ptyd::proto::{ChatPost, ClientMsg, HolderMsg, VERSION, split_frame};
use andromeda_term_hook::install::{
    Status, agy_add, agy_remove, agy_status, codex_add, codex_remove, codex_status, opencode_plugin, opencode_status,
};
use andromeda_term_hook::{Action, Agent, Line, decision, map, opencode_line, opencode_reply};
use serde_json::Value;
use std::path::{Path, PathBuf};
use std::collections::HashMap;
use std::io::{BufRead, ErrorKind, Read, Write};
use std::net::Shutdown;
use std::os::unix::net::UnixStream;
use std::process::ExitCode;
use std::sync::{Arc, Mutex};
use std::time::Duration;

/// Claude waits for each hook; a holder that does not answer in this time counts as an error.
const REPLY_TIMEOUT: Duration = Duration::from_secs(1);

struct Holder {
    stream: UnixStream,
    buf: Vec<u8>,
}

impl Holder {
    fn send(&mut self, msg: ClientMsg) -> std::io::Result<()> {
        self.stream.write_all(&msg.encode())
    }

    /// None: the holder hung up.
    fn recv(&mut self) -> std::io::Result<Option<HolderMsg>> {
        loop {
            match split_frame(&self.buf).map_err(|e| std::io::Error::other(format!("{e:?}")))? {
                Some((tag, payload, used)) => {
                    let msg = HolderMsg::decode_for(tag, payload, VERSION).map_err(|e| std::io::Error::other(format!("{e:?}")));
                    self.buf.drain(..used);
                    return msg.map(Some);
                }
                None => {
                    let mut chunk = [0u8; 4096];
                    match self.stream.read(&mut chunk)? {
                        0 => return Ok(None),
                        n => self.buf.extend_from_slice(&chunk[..n]),
                    }
                }
            }
        }
    }
}

/// None: no ptyd, or one older than version 3.
fn connect() -> std::io::Result<Option<Holder>> {
    let Some(dir) = std::env::var_os("XDG_RUNTIME_DIR") else { return Ok(None) };
    let path = std::path::Path::new(&dir).join("andromeda/ptyd-1.sock");
    let stream = match UnixStream::connect(path) {
        Ok(s) => s,
        Err(e) if matches!(e.kind(), ErrorKind::NotFound | ErrorKind::ConnectionRefused) => return Ok(None),
        Err(e) => return Err(e),
    };
    stream.set_read_timeout(Some(REPLY_TIMEOUT))?;
    let mut holder = Holder { stream, buf: Vec::new() };
    holder.send(ClientMsg::Hello { version: VERSION })?;
    loop {
        match holder.recv()? {
            Some(HolderMsg::Version { version, .. }) if version >= 3 => return Ok(Some(holder)),
            Some(HolderMsg::Version { .. }) | None => return Ok(None),
            Some(_) => {}
        }
    }
}

/// Sends `post` and waits for Posted: after it the holder has checked our tty, so the next post lands after this one.
/// False: the holder hung up.
fn post(holder: &mut Holder, id: u64, post: ChatPost) -> std::io::Result<bool> {
    holder.send(ClientMsg::AgentPost { id, post })?;
    match holder.recv()? {
        Some(HolderMsg::Posted) => Ok(true),
        None => Ok(false),
        Some(other) => Err(std::io::Error::other(format!("unexpected {other:?}"))),
    }
}

/// The stream outlives one failed post or ask: it reports the error and goes on.
fn logged<T>(r: std::io::Result<Option<T>>) -> Option<T> {
    r.unwrap_or_else(|e| {
        eprintln!("andromeda-term-hook: {e}");
        None
    })
}

/// The opencode plugin's child: one connection for posts, one per open ask (the holder keeps one open ask per
/// asker); an ask that ends in the TUI closes its connection, which the holder shows as answered elsewhere.
fn stream(session: Option<u64>) -> std::io::Result<()> {
    let mut stdin = std::io::stdin().lock();
    let Some(id) = session else {
        std::io::copy(&mut stdin, &mut std::io::sink())?;
        return Ok(());
    };
    let out = Arc::new(Mutex::new(()));
    let asks: Arc<Mutex<HashMap<String, UnixStream>>> = Arc::default();
    let mut holder: Option<Holder> = None;
    for line in stdin.split(b'\n') {
        let line = line?;
        let Some(line) = serde_json::from_slice(&line).ok().and_then(|v| opencode_line(&v)) else {
            eprintln!("andromeda-term-hook: not an event: {:.200}", String::from_utf8_lossy(&line));
            continue;
        };
        match line {
            Line::Post(p) => {
                if holder.is_none() {
                    holder = logged(connect());
                }
                // A lost holder connection is opened again for the next post.
                if let Some(h) = holder.as_mut()
                    && logged(post(h, id, p).map(|alive| alive.then_some(()))).is_none()
                {
                    holder = None;
                }
            }
            Line::Ask { id: ask, post: p, always } => {
                let Some(mut h) = logged(connect()) else { continue };
                // Posted first, so the next line's post lands after the ask.
                let sent = (|| {
                    if !post(&mut h, id, p)? {
                        return Ok(None);
                    }
                    h.stream.set_read_timeout(None)?;
                    asks.lock().unwrap().insert(ask.clone(), h.stream.try_clone()?);
                    Ok(Some(()))
                })();
                if logged(sent).is_none() {
                    continue;
                }
                let (out, asks) = (out.clone(), asks.clone());
                std::thread::spawn(move || {
                    let answer = logged(h.recv());
                    asks.lock().unwrap().remove(&ask);
                    let choice = match answer {
                        Some(HolderMsg::AskAnswer { choice }) => choice,
                        Some(HolderMsg::AskDone) | None => return,
                        Some(other) => return eprintln!("andromeda-term-hook: unexpected {other:?}"),
                    };
                    if let Some(reply) = opencode_reply(choice, always) {
                        let _held = out.lock().unwrap();
                        let line = serde_json::json!({ "ask": ask, "reply": reply });
                        let mut stdout = std::io::stdout().lock();
                        // A plugin that is gone has nobody to tell.
                        let _ = writeln!(stdout, "{line}").and_then(|()| stdout.flush());
                    }
                });
            }
            Line::AskEnd { id: ask } => {
                if let Some(s) = asks.lock().unwrap().remove(&ask) {
                    logged(s.shutdown(Shutdown::Both).map(Some));
                }
            }
        }
    }
    Ok(())
}

// An XDG-style variable counts only when it holds an absolute path, as the XDG spec says.
fn home(var: Option<&str>, below_home: &str) -> std::io::Result<PathBuf> {
    match var.and_then(std::env::var_os).map(PathBuf::from) {
        Some(dir) if dir.is_absolute() => Ok(dir),
        _ => std::env::var_os("HOME")
            .map(|h| PathBuf::from(h).join(below_home))
            .ok_or_else(|| std::io::Error::other("HOME is not set")),
    }
}

fn read_file(path: &Path) -> std::io::Result<Option<Vec<u8>>> {
    match std::fs::read(path) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e),
    }
}

// The file a chain of symlinks ends at, also when that file does not exist yet.
fn link_target(path: &Path) -> std::io::Result<PathBuf> {
    let mut path = path.to_path_buf();
    for _ in 0..40 {
        match std::fs::symlink_metadata(&path) {
            Ok(meta) if meta.file_type().is_symlink() => {
                let link = std::fs::read_link(&path)?;
                path = path.parent().map_or_else(|| link.clone(), |dir| dir.join(&link));
            }
            Ok(_) => return Ok(path),
            Err(e) if e.kind() == ErrorKind::NotFound => return Ok(path),
            Err(e) => return Err(e),
        }
    }
    Err(std::io::Error::other(format!("{}: too many symlinks", path.display())))
}

// A symlinked config is written at its target, with the old file's mode; the rename makes a crash leave the old or
// the new file, never half of one.
fn write_file(path: &Path, text: &str) -> std::io::Result<()> {
    let target = link_target(path)?;
    let dir = target.parent().ok_or_else(|| std::io::Error::other("no parent folder"))?;
    std::fs::create_dir_all(dir)?;
    let name = target.file_name().ok_or_else(|| std::io::Error::other("no file name"))?.to_string_lossy();
    let prefix = format!(".{name}.andromeda-");
    // A run killed at the Terminal's timeout leaves its temp file; the caller holds this folder's lock.
    if let Ok(entries) = std::fs::read_dir(dir) {
        for entry in entries.flatten() {
            if entry.file_name().to_string_lossy().starts_with(&prefix) {
                let _ = std::fs::remove_file(entry.path());
            }
        }
    }
    let tmp = dir.join(format!("{prefix}{}", std::process::id()));
    let write = || -> std::io::Result<()> {
        let mut file = std::fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?;
        if let Ok(meta) = std::fs::metadata(&target) {
            file.set_permissions(meta.permissions())?;
        }
        file.write_all(text.as_bytes())?;
        file.sync_all()?;
        std::fs::rename(&tmp, &target)
    };
    write().inspect_err(|_| {
        let _ = std::fs::remove_file(&tmp);
    })
}

// Two of our runs on one config take turns; the lock is on the folder write_file writes in and goes with the handle.
fn lock_folder(path: &Path) -> std::io::Result<std::fs::File> {
    let target = link_target(path)?;
    let dir = target.parent().ok_or_else(|| std::io::Error::other("no parent folder"))?;
    std::fs::create_dir_all(dir)?;
    let handle = std::fs::File::open(dir)?;
    handle.lock()?;
    Ok(handle)
}

// `status` output: the status word, then the file the config resolves to, as raw bytes.
fn print_status(now: Status, path: &Path) -> std::io::Result<()> {
    use std::os::unix::ffi::OsStrExt;
    let target = link_target(path)?;
    let mut out = std::io::stdout().lock();
    out.write_all(format!("{}\n", now.name()).as_bytes())?;
    out.write_all(target.as_os_str().as_bytes())?;
    out.write_all(b"\n")
}

// Pretty JSON in the old file's style: one line stays one line, and the old indent unit and final newline stay.
fn json_text(value: &Value, old: Option<&[u8]>) -> std::io::Result<String> {
    let old = old.map(String::from_utf8_lossy);
    if old.as_deref().is_some_and(|t| !t.trim().contains('\n')) {
        return Ok(serde_json::to_string(value)? + "\n");
    }
    let unit = old
        .as_deref()
        .and_then(|t| t.lines().skip(1).map(|l| &l[..l.len() - l.trim_start().len()]).find(|w| !w.is_empty()))
        .unwrap_or("  ");
    let mut text = String::new();
    for line in serde_json::to_string_pretty(value)?.lines() {
        let body = line.trim_start_matches(' ');
        text.push_str(&unit.repeat((line.len() - body.len()) / 2));
        text.push_str(body);
        text.push('\n');
    }
    if old.as_deref().is_some_and(|t| !t.ends_with('\n')) {
        text.pop();
    }
    Ok(text)
}

#[derive(Clone, Copy)]
enum Change {
    Install,
    Uninstall,
}

#[derive(Clone, Copy)]
enum Verb {
    Status,
    Change(Change),
}

// A meson build names the installed paths; a cargo build (tests, development) uses itself and embeds the plugin.
fn hook_exe() -> std::io::Result<String> {
    if let Some(path) = option_env!("ANDROMEDA_TERM_HOOK") {
        return Ok(path.into());
    }
    let exe = std::env::current_exe()?;
    let exe = exe.to_str().ok_or_else(|| std::io::Error::other("the hook path is not UTF-8"))?;
    if exe.ends_with(" (deleted)") {
        return Err(std::io::Error::other("the hook binary was replaced: run the new one"));
    }
    Ok(exe.into())
}

// An entry that names a removed hook or plugin is stale, and install refuses to write one.
fn absent<'a>(targets: &[&'a str]) -> Option<&'a str> {
    targets.iter().copied().find(|t| !Path::new(t).exists())
}

fn apply_targets(now: Status, targets: &[&str]) -> Status {
    match (now, absent(targets)) {
        (Status::Installed, Some(_)) => Status::Stale,
        (now, _) => now,
    }
}

// Each kind has its own exit code, so the Terminal setting can name it in the user's language.
enum ConfigError {
    Refused(String),
    NotInstalled(String),
    Write(std::io::Error),
    Io(std::io::Error),
}

const EXIT_REFUSED: u8 = 3;
const EXIT_NOT_INSTALLED: u8 = 4;
const EXIT_WRITE: u8 = 5;

impl From<std::io::Error> for ConfigError {
    fn from(e: std::io::Error) -> Self {
        Self::Io(e)
    }
}

impl std::fmt::Display for ConfigError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Refused(text) | Self::NotInstalled(text) => f.write_str(text),
            Self::Write(e) | Self::Io(e) => e.fmt(f),
        }
    }
}

fn not_ours(path: &Path) -> ConfigError {
    ConfigError::Refused(format!("{} is not ours: left as it is", path.display()))
}

fn not_installed(gone: &str) -> ConfigError {
    ConfigError::NotInstalled(format!("{gone} is not installed"))
}

type Add = fn(Option<Value>, &str) -> Result<Value, String>;
type Remove = fn(Option<Value>) -> Result<Value, String>;
type StatusOf = fn(Option<Value>, &str) -> Status;

fn configure_json(
    verb: Verb,
    path: &Path,
    exe: &str,
    add: Add,
    remove: Remove,
    status: StatusOf,
) -> Result<(), ConfigError> {
    let _lock = match verb {
        Verb::Status => None,
        Verb::Change(_) => Some(lock_folder(path)?),
    };
    let bytes = read_file(path)?;
    let parsed = bytes.as_deref().map(serde_json::from_slice::<Value>).transpose();
    let now = match &parsed {
        Ok(file) => apply_targets(status(file.clone(), exe), &[exe]),
        Err(_) => Status::Foreign,
    };
    let change = match verb {
        Verb::Status => {
            return Ok(print_status(now, path)?);
        }
        Verb::Change(change) => change,
    };
    let file = parsed.map_err(|e| ConfigError::Refused(format!("{}: {e}: left as it is", path.display())))?;
    let next = match (change, now) {
        (Change::Install, Status::Installed) | (Change::Uninstall, Status::Missing) => return Ok(()),
        (_, Status::Foreign) => return Err(not_ours(path)),
        (Change::Install, Status::Missing | Status::Stale) => match absent(&[exe]) {
            Some(gone) => return Err(not_installed(gone)),
            None => add(file, exe),
        },
        (Change::Uninstall, Status::Installed | Status::Stale) => remove(file),
    }
    .map_err(|e| ConfigError::Refused(format!("{}: {e}", path.display())))?;
    write_file(path, &json_text(&next, bytes.as_deref())?).map_err(ConfigError::Write)
}

fn configure_opencode(verb: Verb, exe: &str) -> Result<(), ConfigError> {
    let path = home(Some("XDG_CONFIG_HOME"), ".config")?.join("opencode/plugins/andromeda-terminal.js");
    let plugin = option_env!("ANDROMEDA_TERM_PLUGIN");
    let targets: Vec<&str> = std::iter::once(exe).chain(plugin).collect();
    let expected = opencode_plugin(plugin, exe);
    let _lock = match verb {
        Verb::Status => None,
        Verb::Change(_) => Some(lock_folder(&path)?),
    };
    let text = read_file(&path)?.map(|b| String::from_utf8_lossy(&b).into_owned());
    let now = apply_targets(opencode_status(text.as_deref(), &expected), &targets);
    let change = match verb {
        Verb::Status => {
            return Ok(print_status(now, &path)?);
        }
        Verb::Change(change) => change,
    };
    match (change, now) {
        (Change::Install, Status::Installed) | (Change::Uninstall, Status::Missing) => Ok(()),
        (_, Status::Foreign) => Err(not_ours(&path)),
        (Change::Install, Status::Missing | Status::Stale) => match absent(&targets) {
            Some(gone) => Err(not_installed(gone)),
            None => write_file(&path, &expected).map_err(ConfigError::Write),
        },
        (Change::Uninstall, Status::Installed | Status::Stale) => std::fs::remove_file(&path).map_err(ConfigError::Write),
    }
}

// The Terminal setting's backend.
fn configure(verb: Verb, agent: Agent) -> Result<(), ConfigError> {
    let exe = hook_exe()?;
    match agent {
        Agent::Claude => Err(ConfigError::Refused("claude reads the managed drop-in in /etc/claude-code".into())),
        Agent::Codex => {
            let path = home(Some("CODEX_HOME"), ".codex")?.join("hooks.json");
            configure_json(verb, &path, &exe, codex_add, codex_remove, codex_status)
        }
        Agent::Agy => {
            let path = home(None, ".gemini/config")?.join("hooks.json");
            configure_json(verb, &path, &exe, agy_add, agy_remove, agy_status)
        }
        Agent::Opencode => configure_opencode(verb, &exe),
    }
}

fn configure_args(args: &[String]) -> Option<(Verb, &str)> {
    let [verb, agent] = args else { return None };
    let verb = match verb.as_str() {
        "install" => Verb::Change(Change::Install),
        "uninstall" => Verb::Change(Change::Uninstall),
        "status" => Verb::Status,
        _ => return None,
    };
    Some((verb, agent))
}

fn run(args: &[String]) -> std::io::Result<()> {
    let session = std::env::var("ANDROMEDA_TERM_SESSION").ok().and_then(|v| v.parse::<u64>().ok());
    if args == ["--agent", "opencode"] {
        return stream(session);
    }
    // Read the whole event first, also outside a session or on a bad argument: the agent writes it into the pipe.
    let mut input = Vec::new();
    std::io::stdin().read_to_end(&mut input)?;
    let agent = match args {
        [] => Agent::Claude,
        [flag, name] if flag == "--agent" => {
            Agent::parse(name).ok_or_else(|| std::io::Error::other(format!("unknown agent {name}")))?
        }
        _ => return Err(std::io::Error::other("usage: andromeda-term-hook [--agent claude|codex|agy|opencode] | install|uninstall|status codex|agy|opencode")),
    };
    let Some(id) = session else { return Ok(()) };
    let event = serde_json::from_slice(&input).map_err(std::io::Error::other)?;
    let (ask, suggestions) = match map(agent, &event) {
        Action::Posts(posts) if posts.is_empty() => return Ok(()),
        Action::Posts(posts) => {
            let Some(mut holder) = connect()? else { return Ok(()) };
            for p in posts {
                if !post(&mut holder, id, p)? {
                    break;
                }
            }
            return Ok(());
        }
        Action::Ask { post, suggestions } => (post, suggestions),
    };
    let Some(mut holder) = connect()? else { return Ok(()) };
    if !post(&mut holder, id, ask)? {
        return Ok(());
    }
    // Claude kills the hook at its timeout or when the user answers in the terminal; the holder then ends the ask.
    holder.stream.set_read_timeout(None)?;
    match holder.recv()? {
        Some(HolderMsg::AskAnswer { choice }) => {
            if let Some(out) = decision(choice, &suggestions) {
                println!("{out}");
            }
            Ok(())
        }
        Some(HolderMsg::AskDone) | None => Ok(()),
        Some(other) => Err(std::io::Error::other(format!("unexpected {other:?}"))),
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let Some((verb, agent)) = configure_args(&args) {
        let result = match Agent::parse(agent) {
            Some(agent) => configure(verb, agent),
            None => Err(ConfigError::Io(std::io::Error::other(format!("unknown agent {agent}")))),
        };
        return match result {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("andromeda-term-hook: {e}");
                match e {
                    ConfigError::Refused(_) => ExitCode::from(EXIT_REFUSED),
                    ConfigError::NotInstalled(_) => ExitCode::from(EXIT_NOT_INSTALLED),
                    ConfigError::Write(_) => ExitCode::from(EXIT_WRITE),
                    ConfigError::Io(_) => ExitCode::FAILURE,
                }
            }
        };
    }
    match run(&args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            // Any exit code but 2 is a non-blocking error for Claude: the agent goes on without the chat item.
            eprintln!("andromeda-term-hook: {e}");
            ExitCode::FAILURE
        }
    }
}
