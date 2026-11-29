//! The default launch for a `SpawnView` that brings no argv or no env (a phone's New tab): a helper program
//! (`andromeda-terminal default-launch`) prints what the window would start. It runs on its own thread, so the
//! holder's loop never waits on it; the result comes back through a pipe the loop polls.

use std::collections::HashMap;
use std::io::Read;
use std::os::fd::{AsFd, BorrowedFd, OwnedFd};
use std::process::{Command, Stdio};
use std::sync::mpsc::{Receiver, Sender, channel};
use std::time::{Duration, Instant};

use rustix::pipe::{PipeFlags, pipe_with};

/// The helper gets this long; a hung one is killed and the spawn fails.
const TIMEOUT: Duration = Duration::from_secs(5);
/// Helpers running at once; more `SpawnView`s that need one fail at once.
const MAX_RUNNING: usize = 4;
/// The most output a helper may print.
const MAX_OUTPUT: u64 = 1 << 20;

/// What the window gives a new session: the shell launch (`argv` with the `shell_env` it needs) and the base `env`
/// every session gets.
#[derive(Debug, PartialEq, Eq)]
pub struct Launch {
    pub argv: Vec<String>,
    pub shell_env: Vec<String>,
    pub env: Vec<String>,
}

impl Launch {
    /// The argv and env for a request that brought `argv` and `env`, either of them empty. The shell argv never goes
    /// without its shell env; a request's own argv never gets it.
    pub fn complete(self, argv: Vec<String>, env: Vec<String>) -> (Vec<String>, Vec<String>) {
        let base = if env.is_empty() { self.env } else { env };
        if argv.is_empty() { (self.argv, [base, self.shell_env].concat()) } else { (argv, base) }
    }
}

/// Parses the helper's output: items `argv <item>`, `shell-env <NAME=value>` and `env <NAME=value>`, each ended by NUL.
pub fn parse(out: &[u8]) -> Result<Launch, String> {
    let malformed = || "default launch: malformed output".to_string();
    let text = std::str::from_utf8(out).map_err(|_| "default launch: output is not UTF-8".to_string())?;
    let body = text.strip_suffix('\0').ok_or("default launch: output does not end with NUL")?;
    let mut launch = Launch { argv: Vec::new(), shell_env: Vec::new(), env: Vec::new() };
    for item in body.split('\0') {
        match item.split_once(' ').ok_or_else(malformed)? {
            ("argv", a) if !a.is_empty() => launch.argv.push(a.to_string()),
            ("shell-env", kv) if kv.contains('=') => launch.shell_env.push(kv.to_string()),
            ("env", kv) if kv.contains('=') => launch.env.push(kv.to_string()),
            _ => return Err(malformed()),
        }
    }
    if launch.argv.is_empty() || launch.env.is_empty() {
        return Err(malformed());
    }
    Ok(launch)
}

fn run(helper: &str) -> Result<Launch, String> {
    let mut child = Command::new(helper)
        .arg("default-launch")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| format!("{helper}: {e}"))?;
    let stdout = child.stdout.take().ok_or("default launch: no stdout")?;
    let (out_tx, out_rx) = channel();
    // A descendant can hold stdout open past the helper's exit: the reader then outlives this call, not the deadline.
    let reader = std::thread::Builder::new().name("ptyd-launch-read".into()).spawn(move || {
        let mut out = Vec::new();
        let _ = out_tx.send(stdout.take(MAX_OUTPUT).read_to_end(&mut out).map(|_| out));
    });
    let deadline = Instant::now() + TIMEOUT;
    let timed_out = |child: &mut std::process::Child| {
        let _ = child.kill();
        let _ = child.wait();
        format!("{helper} default-launch timed out")
    };
    if let Err(e) = reader {
        let _ = child.kill();
        let _ = child.wait();
        return Err(format!("default launch: {e}"));
    }
    let status = loop {
        match child.try_wait() {
            Ok(Some(status)) => break status,
            Ok(None) if Instant::now() < deadline => std::thread::sleep(Duration::from_millis(10)),
            Ok(None) => return Err(timed_out(&mut child)),
            Err(e) => return Err(format!("{helper}: {e}")),
        }
    };
    let out = match out_rx.recv_timeout(deadline.saturating_duration_since(Instant::now())) {
        Ok(read) => read.map_err(|e| e.to_string())?,
        Err(_) => return Err(format!("{helper} default-launch: output did not end")),
    };
    if !status.success() {
        return Err(format!("{helper} default-launch: {status}"));
    }
    parse(&out)
}

/// Launch requests in flight, each with what its `SpawnView` brought.
pub struct Launches<T> {
    wake: OwnedFd,
    wake_tx: std::sync::Arc<OwnedFd>,
    tx: Sender<(u64, Result<Launch, String>)>,
    rx: Receiver<(u64, Result<Launch, String>)>,
    waiting: HashMap<u64, T>,
    next: u64,
}

impl<T> Launches<T> {
    pub fn new() -> std::io::Result<Self> {
        let (wake, wake_tx) = pipe_with(PipeFlags::CLOEXEC | PipeFlags::NONBLOCK)?;
        let (tx, rx) = channel();
        Ok(Self { wake, wake_tx: std::sync::Arc::new(wake_tx), tx, rx, waiting: HashMap::new(), next: 1 })
    }

    /// Runs `helper` for `request`; Err with the reason when too many already run or no thread starts.
    pub fn start(&mut self, helper: &str, request: T) -> Result<(), (T, String)> {
        if self.waiting.len() >= MAX_RUNNING {
            return Err((request, "too many sessions starting".into()));
        }
        let token = self.next;
        let (helper, tx, wake) = (helper.to_string(), self.tx.clone(), std::sync::Arc::clone(&self.wake_tx));
        let spawned = std::thread::Builder::new().name("ptyd-launch".into()).spawn(move || {
            let _ = tx.send((token, run(&helper)));
            let _ = rustix::io::write(&*wake, &[1]);
        });
        if let Err(e) = spawned {
            return Err((request, format!("default launch: {e}")));
        }
        self.next += 1;
        self.waiting.insert(token, request);
        Ok(())
    }

    pub fn wake_fd(&self) -> BorrowedFd<'_> {
        self.wake.as_fd()
    }

    /// Empties the wake pipe and returns each finished request with its result.
    pub fn take(&mut self) -> Vec<(T, Result<Launch, String>)> {
        let mut buf = [0u8; 64];
        while matches!(rustix::io::read(&self.wake, &mut buf), Ok(n) if n > 0) {}
        let mut done = Vec::new();
        while let Ok((token, result)) = self.rx.try_recv() {
            if let Some(request) = self.waiting.remove(&token) {
                done.push((request, result));
            }
        }
        done
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tagged_items_parse_into_their_parts() {
        let out = b"argv /bin/zsh\0argv -l\0shell-env ZDOTDIR=/x\0env HOME=/home/u\0env A=b c\0";
        let want = Launch {
            argv: vec!["/bin/zsh".into(), "-l".into()],
            shell_env: vec!["ZDOTDIR=/x".into()],
            env: vec!["HOME=/home/u".into(), "A=b c".into()],
        };
        assert_eq!(parse(out), Ok(want));
    }

    #[test]
    fn output_without_argv_env_or_end_is_refused() {
        for bad in [
            &b"env HOME=/h\0"[..],
            b"argv /bin/sh\0",
            b"argv /bin/sh\0env HOME=/h",
            b"argv /bin/sh\0env NOEQUALS\0",
            b"argv \0env HOME=/h\0",
            b"argv /bin/sh\0other X=1\0env HOME=/h\0",
        ] {
            assert!(parse(bad).is_err(), "{:?}", String::from_utf8_lossy(bad));
        }
    }

    #[test]
    fn the_shell_argv_keeps_its_shell_env_and_a_request_argv_gets_none() {
        let launch = || Launch { argv: vec!["bash".into()], shell_env: vec!["ENV=/i".into()], env: vec!["HOME=/h".into()] };
        let v = |items: &[&str]| items.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(launch().complete(vec![], vec![]), (v(&["bash"]), v(&["HOME=/h", "ENV=/i"])));
        assert_eq!(launch().complete(vec![], v(&["PATH=/p"])), (v(&["bash"]), v(&["PATH=/p", "ENV=/i"])));
        assert_eq!(launch().complete(v(&["codex"]), vec![]), (v(&["codex"]), v(&["HOME=/h"])));
    }
}
