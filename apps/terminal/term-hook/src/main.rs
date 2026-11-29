//! Claude Code hook for every event (packaging: /etc/claude-code/managed-settings.d/50-andromeda.json). It posts the
//! event to the chat of the Andromeda Terminal session it runs in (ANDROMEDA_TERM_SESSION) and, for a
//! PermissionRequest, waits for a viewer's answer. Outside a session, or with no ptyd, it does nothing.
use andromeda_ptyd::proto::{ClientMsg, HolderMsg, VERSION, split_frame};
use andromeda_term_hook::{Action, decision, map};
use std::io::{ErrorKind, Read, Write};
use std::os::unix::net::UnixStream;
use std::process::ExitCode;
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

fn run() -> std::io::Result<()> {
    // Read the whole event first, also outside a session: Claude writes it into the pipe.
    let mut input = Vec::new();
    std::io::stdin().read_to_end(&mut input)?;
    let Some(id) = std::env::var("ANDROMEDA_TERM_SESSION").ok().and_then(|v| v.parse::<u64>().ok()) else {
        return Ok(());
    };
    let event = serde_json::from_slice(&input).map_err(std::io::Error::other)?;
    let (post, suggestions) = match map(&event) {
        Action::Nothing => return Ok(()),
        Action::Post(post) => (post, None),
        Action::Ask { post, suggestions } => (post, Some(suggestions)),
    };
    let Some(mut holder) = connect()? else { return Ok(()) };
    holder.send(ClientMsg::AgentPost { id, post })?;
    let Some(suggestions) = suggestions else {
        // Posted comes after the holder checked our tty, so the next hook's post lands after this one.
        return match holder.recv()? {
            Some(HolderMsg::Posted) | None => Ok(()),
            Some(other) => Err(std::io::Error::other(format!("unexpected {other:?}"))),
        };
    };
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
