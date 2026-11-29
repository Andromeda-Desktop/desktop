//! Agent hook for every event (Claude: /etc/claude-code/managed-settings.d/50-andromeda.json; others `--agent`). It
//! posts the event to the chat of the Andromeda Terminal session it runs in (ANDROMEDA_TERM_SESSION) and, for a
//! PermissionRequest, waits for a viewer's answer. Outside a session, or with no ptyd, it does nothing.
//! With `--agent opencode` it runs for the plugin's life: NDJSON events on stdin, ask replies on stdout.
use andromeda_ptyd::proto::{ChatPost, ClientMsg, HolderMsg, VERSION, split_frame};
use andromeda_term_hook::{Action, Agent, Line, decision, map, opencode_line, opencode_reply};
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

fn run() -> std::io::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let session = std::env::var("ANDROMEDA_TERM_SESSION").ok().and_then(|v| v.parse::<u64>().ok());
    if args == ["--agent", "opencode"] {
        return stream(session);
    }
    // Read the whole event first, also outside a session or on a bad argument: the agent writes it into the pipe.
    let mut input = Vec::new();
    std::io::stdin().read_to_end(&mut input)?;
    let agent = match args.as_slice() {
        [] => Agent::Claude,
        [flag, name] if flag == "--agent" => {
            Agent::parse(name).ok_or_else(|| std::io::Error::other(format!("unknown agent {name}")))?
        }
        _ => return Err(std::io::Error::other("usage: andromeda-term-hook [--agent claude|codex|agy|opencode]")),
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
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            // Any exit code but 2 is a non-blocking error for Claude: the agent goes on without the chat item.
            eprintln!("andromeda-term-hook: {e}");
            ExitCode::FAILURE
        }
    }
}
