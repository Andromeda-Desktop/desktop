use std::collections::VecDeque;
use std::io::Write;
use std::mem::MaybeUninit;
use std::os::fd::OwnedFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use andromeda_ptyd::holder::{Config, Holder};
use andromeda_ptyd::marks::{Mark, MarkParser};
use andromeda_ptyd::status::{Kind, Report, State, Status, Terminator};
use andromeda_ptyd::proto::{
    AskState, ChatBody, ChatPost, ClientMsg, CommandEntry, ExitCause, HolderMsg, LastCommand, SessionInfo, SizeOwner, VERSION, WinSize, WorkspaceInfo,
    split_frame,
};
use rustix::net::{RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags, recvmsg};

#[cfg(target_os = "linux")]
const RECV_FLAGS: RecvFlags = RecvFlags::CMSG_CLOEXEC;
#[cfg(not(target_os = "linux"))]
const RECV_FLAGS: RecvFlags = RecvFlags::empty();

/// The process exists, a zombie included.
fn exists(pid: &str) -> bool {
    pid.parse::<i32>()
        .ok()
        .and_then(rustix::process::Pid::from_raw)
        .is_some_and(|pid| rustix::process::test_kill_process(pid).is_ok())
}

const TIMEOUT: Duration = Duration::from_secs(5);

fn start(config: Config) -> (tempfile::TempDir, PathBuf) {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("ptyd.sock");
    let listener = UnixListener::bind(&path).unwrap();
    let config = Config {
        idle_exit: None,
        ..config
    };
    std::thread::spawn(move || Holder::new(listener, config).unwrap().run().unwrap());
    (dir, path)
}

struct TestClient {
    stream: UnixStream,
    buf: Vec<u8>,
    fds: VecDeque<OwnedFd>,
    /// The version of this client's last `Hello`.
    hello: u32,
    /// Messages after `Version` use the lower of `hello` and its version.
    version: u32,
}

impl TestClient {
    fn connect(path: &Path) -> Self {
        TestClient {
            stream: UnixStream::connect(path).unwrap(),
            buf: Vec::new(),
            fds: VecDeque::new(),
            hello: 2,
            version: 2,
        }
    }

    fn send(&mut self, msg: ClientMsg) {
        if let ClientMsg::Hello { version } = msg {
            self.hello = version;
        }
        self.stream.write_all(&msg.encode()).unwrap();
    }

    /// Next message, with the pty fd it carries.
    fn recv(&mut self) -> (HolderMsg, Option<OwnedFd>) {
        self.try_recv(TIMEOUT).expect("no message from the holder")
    }

    fn try_recv(&mut self, wait: Duration) -> Option<(HolderMsg, Option<OwnedFd>)> {
        let deadline = Instant::now() + wait;
        loop {
            if let Some((tag, payload, used)) = split_frame(&self.buf).unwrap() {
                let msg = HolderMsg::decode_for(tag, payload, self.version).unwrap();
                if let HolderMsg::Version { version, .. } = msg {
                    self.version = version.min(self.hello);
                }
                self.buf.drain(..used);
                let fd = matches!(msg, HolderMsg::Spawned { .. } | HolderMsg::Attached { .. })
                    .then(|| self.fds.pop_front())
                    .flatten();
                return Some((msg, fd));
            }
            let left = deadline.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return None;
            }
            self.stream.set_read_timeout(Some(left)).unwrap();
            let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
            let mut control = RecvAncillaryBuffer::new(&mut space);
            let mut chunk = [0u8; 65536];
            let n = match recvmsg(
                &self.stream,
                &mut [std::io::IoSliceMut::new(&mut chunk)],
                &mut control,
                RECV_FLAGS,
            ) {
                Ok(r) => r.bytes,
                Err(rustix::io::Errno::AGAIN | rustix::io::Errno::INTR) => continue,
                Err(e) => panic!("recvmsg: {e}"),
            };
            assert!(n > 0, "holder closed the connection");
            for msg in control.drain() {
                if let RecvAncillaryMessage::ScmRights(fds) = msg {
                    self.fds.extend(fds);
                }
            }
            self.buf.extend_from_slice(&chunk[..n]);
        }
    }

    fn spawn(&mut self, argv: &[&str]) -> (u64, OwnedFd) {
        self.send(ClientMsg::Spawn {
            req: 7,
            size: WinSize {
                cols: 80,
                rows: 24,
                xpixel: 0,
                ypixel: 0,
            },
            cwd: String::new(),
            argv: argv.iter().map(|s| s.to_string()).collect(),
            env: vec!["PATH=/usr/bin:/bin".into()],
        });
        match self.recv() {
            (HolderMsg::Spawned { req: 7, id }, Some(fd)) => (id, fd),
            other => panic!("expected Spawned with a fd, got {:?}", other.0),
        }
    }

    /// Reads output until `pred` holds for all bytes seen; answers WantSnapshot at the received offset.
    fn read_until(
        &mut self,
        id: u64,
        start: u64,
        mut seen: Vec<u8>,
        pred: impl Fn(&[u8]) -> bool,
    ) -> Vec<u8> {
        let mut end = start;
        while !pred(&seen) {
            match self.recv().0 {
                HolderMsg::Output {
                    id: i,
                    offset,
                    bytes,
                } if i == id => {
                    end = offset + bytes.len() as u64;
                    seen.extend_from_slice(&bytes);
                }
                HolderMsg::WantSnapshot { id: i } if i == id => self.send(ClientMsg::Snapshot {
                    id,
                    offset: end,
                    blob: b"snap".to_vec(),
                }),
                HolderMsg::Exited { .. } => panic!(
                    "exited before the expected output: {:?}",
                    String::from_utf8_lossy(&seen)
                ),
                _ => {}
            }
        }
        seen
    }
}

fn contains(hay: &[u8], needle: &str) -> bool {
    hay.windows(needle.len()).any(|w| w == needle.as_bytes())
}

fn wait_for(cond: impl Fn() -> bool, within: Duration) -> bool {
    let deadline = Instant::now() + within;
    while Instant::now() < deadline {
        if cond() {
            return true;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    cond()
}

/// The orphan list, asked once.
fn wait_for_orphans_or_none(c: &mut TestClient) -> Vec<u64> {
    c.send(ClientMsg::List);
    let deadline = Instant::now() + TIMEOUT;
    loop {
        match c.try_recv(deadline.saturating_duration_since(Instant::now())).map(|m| m.0) {
            Some(HolderMsg::Orphans { ids }) => return ids,
            Some(_) => {}
            None => panic!("no orphan list"),
        }
    }
}

/// The holder sees a client hang up asynchronously: ask until the orphans show.
fn wait_for_orphans(c: &mut TestClient) -> Vec<u64> {
    let deadline = Instant::now() + TIMEOUT;
    loop {
        c.send(ClientMsg::List);
        let HolderMsg::Orphans { ids } = c.recv().0 else {
            panic!("no orphan list")
        };
        if !ids.is_empty() || Instant::now() > deadline {
            return ids;
        }
    }
}

#[test]
fn hello_answers_the_protocol_version() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    c.send(ClientMsg::Hello { version: VERSION });
    assert_eq!(
        c.recv().0,
        HolderMsg::Version {
            version: andromeda_ptyd::proto::VERSION,
            min: andromeda_ptyd::proto::MIN_VERSION,
        }
    );
}

#[test]
fn spawn_streams_output_then_exit_status() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&["sh", "-c", "printf hello; exit 3"]);
    let mut seen = Vec::new();
    let status = loop {
        match c.recv().0 {
            HolderMsg::Output { bytes, .. } => seen.extend_from_slice(&bytes),
            HolderMsg::Exited { id: i, status, .. } if i == id => break status,
            _ => {}
        }
    };
    assert!(contains(&seen, "hello"));
    assert_eq!(status, 3 << 8);
}

/// Kills a session that never printed, by its scope, as systemd-oomd does (marked with its xattrs first when
/// `marked`); returns the cause the window hears. None when this machine has no usable systemd user manager.
#[cfg(target_os = "linux")]
fn kill_scope(marked: bool) -> Option<ExitCause> {
    let systemctl = |args: &[&str]| std::process::Command::new("systemctl").arg("--user").args(args).output();
    let state = systemctl(&["is-system-running"]).map(|o| String::from_utf8_lossy(&o.stdout).trim().to_owned());
    if !state.as_deref().is_ok_and(|s| s == "running" || s == "degraded") {
        eprintln!("skipped: no running systemd user manager");
        return None;
    }
    let prefix = format!("ptyd-test-{}", if marked { "oom" } else { "kill" });
    let (_dir, path) = start(Config { scope: Some(prefix.clone()), ..Config::default() });
    let mut c = TestClient::connect(&path);
    c.send(ClientMsg::Hello { version: VERSION });
    assert!(matches!(c.recv().0, HolderMsg::Version { .. }));
    let mut env = vec!["PATH=/usr/bin:/bin".to_string()];
    env.extend(["XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"].iter().filter_map(|k| Some(format!("{k}={}", std::env::var(k).ok()?))));
    c.send(ClientMsg::Spawn {
        req: 7,
        size: WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 },
        cwd: String::new(),
        argv: ["sleep", "30"].map(String::from).to_vec(),
        env,
    });
    let (HolderMsg::Spawned { id, .. }, Some(_fd)) = c.recv() else {
        panic!("no Spawned");
    };
    let unit = format!("{prefix}-{}s{id}.scope", std::process::id());
    // The holder runs in this process: it has found the scope once one of our fds is its folder.
    let deadline = Instant::now() + Duration::from_secs(10);
    let cgroup = loop {
        let held = std::fs::read_dir("/proc/self/fd")
            .unwrap()
            .filter_map(|e| std::fs::read_link(e.ok()?.path()).ok())
            .find(|p| p.starts_with("/sys/fs/cgroup") && p.file_name().is_some_and(|n| n.to_str() == Some(unit.as_str())));
        if let Some(path) = held {
            break path;
        }
        assert!(Instant::now() < deadline, "the holder never opened {unit}");
        std::thread::sleep(Duration::from_millis(10));
    };
    if marked {
        for (name, value) in [("user.oomd_ooms", b"1"), ("user.oomd_kill", b"2")] {
            if let Err(e) = rustix::fs::setxattr(&cgroup, name, value, rustix::fs::XattrFlags::empty()) {
                eprintln!("skipped: cgroup xattrs not writable here ({e})");
                return None;
            }
        }
    }
    assert!(systemctl(&["kill", "--signal=SIGKILL", &unit]).unwrap().status.success());
    loop {
        if let HolderMsg::Exited { id: i, status, cause } = c.recv().0
            && i == id
        {
            assert_eq!(status, libc::SIGKILL);
            return Some(cause);
        }
    }
}

#[cfg(target_os = "linux")]
#[test]
fn a_session_killed_by_systemd_oomd_exits_out_of_memory() {
    if let Some(cause) = kill_scope(true) {
        assert!(matches!(cause, ExitCause::OutOfMemory { processes: 2, .. }), "{cause:?}");
    }
}

#[cfg(target_os = "linux")]
#[test]
fn a_session_killed_otherwise_exits_normally() {
    if let Some(cause) = kill_scope(false) {
        assert_eq!(cause, ExitCause::Normal);
    }
}

#[test]
fn child_gets_default_signals_when_the_holder_ignores_them() {
    // SAFETY: setting a disposition touches no memory; the in-process holder inherits it as one started from a script.
    #[allow(unsafe_code)]
    let old = unsafe { libc::signal(libc::SIGINT, libc::SIG_IGN) };
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&["sh", "-c", "kill -INT $$; echo ALIVE"]);
    // The child exists once spawn answers: the other tests in this process get SIGINT back.
    #[allow(unsafe_code)]
    unsafe {
        libc::signal(libc::SIGINT, old);
    }
    let mut seen = Vec::new();
    let status = loop {
        match c.recv().0 {
            HolderMsg::Output { bytes, .. } => seen.extend_from_slice(&bytes),
            HolderMsg::Exited { id: i, status, .. } if i == id => break status,
            _ => {}
        }
    };
    assert!(!contains(&seen, "ALIVE"));
    assert_eq!(status, libc::SIGINT);
}

#[test]
fn orphaned_session_replays_and_takes_input_after_reattach() {
    let (_dir, path) = start(Config::default());
    let mut first = TestClient::connect(&path);
    let (id, fd) = first.spawn(&["cat"]);
    rustix::io::write(&fd, b"one\n").unwrap();
    first.read_until(id, 0, Vec::new(), |s| contains(s, "one\r\none"));
    drop((first, fd));

    let mut second = TestClient::connect(&path);
    let listed = wait_for_orphans(&mut second);
    assert_eq!(listed, vec![id]);
    second.send(ClientMsg::Attach { id });
    let (
        HolderMsg::Attached {
            offset: 0,
            snapshot,
            tail,
            ..
        },
        Some(fd),
    ) = second.recv()
    else {
        panic!("not attached")
    };
    assert!(snapshot.is_empty());
    assert!(
        contains(&tail, "one\r\none"),
        "tail {:?}",
        String::from_utf8_lossy(&tail)
    );

    rustix::io::write(&fd, b"two\n").unwrap();
    let (HolderMsg::Output { offset, bytes, .. }, _) = second.recv() else {
        panic!("no output")
    };
    assert_eq!(offset, tail.len() as u64);
    let end = offset + bytes.len() as u64;
    second.read_until(id, end, [tail, bytes].concat(), |s| {
        contains(s, "two\r\ntwo")
    });
}

#[test]
fn snapshot_replaces_the_tail_it_covers() {
    let (_dir, path) = start(Config {
        snapshot_at: 8,
        ..Config::default()
    });
    let mut first = TestClient::connect(&path);
    let (id, _fd) = first.spawn(&["sh", "-c", "printf 0123456789; exec cat"]);
    first.read_until(id, 0, Vec::new(), |s| contains(s, "0123456789"));
    loop {
        if let HolderMsg::WantSnapshot { id: i } = first.recv().0 {
            first.send(ClientMsg::Snapshot {
                id: i,
                offset: 10,
                blob: b"snap".to_vec(),
            });
            break;
        }
    }
    drop(first);

    let mut second = TestClient::connect(&path);
    wait_for_orphans(&mut second);
    second.send(ClientMsg::Attach { id });
    let (
        HolderMsg::Attached {
            offset,
            snapshot,
            tail,
            ..
        },
        _,
    ) = second.recv()
    else {
        panic!("not attached")
    };
    assert_eq!(
        (offset, snapshot.as_slice(), tail.as_slice()),
        (10, b"snap".as_slice(), b"".as_slice())
    );
}

/// A resting session holds a packed snapshot and no output; a window that attaches gets the same bytes back.
#[test]
fn a_resting_session_trades_its_output_for_a_snapshot() {
    let (_dir, path) = start(Config {
        rest: Duration::ZERO,
        ..Config::default()
    });
    let mut first = TestClient::connect(&path);
    let (id, _fd) = first.spawn(&["sh", "-c", "head -c 300000 /dev/zero | tr '\\0' a; exec cat"]);
    let state: Vec<u8> = (0..200_000u32).flat_map(|i| (i / 7).to_le_bytes()).collect();
    let mut end = 0;
    let mut answered = 0;
    while answered < 300_000 {
        match first.recv().0 {
            HolderMsg::Output { offset, bytes, .. } => end = offset + bytes.len() as u64,
            HolderMsg::WantSnapshot { .. } => {
                first.send(ClientMsg::Snapshot { id, offset: end, blob: state.clone() });
                answered = end;
                // The rest of the output may stay under the size a snapshot is asked for.
                if end >= 256 << 10 {
                    break;
                }
            }
            _ => {}
        }
    }
    drop(first);

    let mut second = TestClient::connect(&path);
    wait_for_orphans(&mut second);
    second.send(ClientMsg::Attach { id });
    let (HolderMsg::Attached { offset, snapshot, .. }, _) = second.recv() else {
        panic!("not attached")
    };
    assert_eq!(offset, answered);
    assert!(snapshot == state, "the snapshot changed while it was packed");
}

#[test]
fn attached_output_flows_past_the_tail_cap_without_a_snapshot() {
    let cap = 4096;
    let (_dir, path) = start(Config {
        tail_cap: cap,
        snapshot_at: 1024,
        ..Config::default()
    });
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        "head -c 100000 /dev/zero | tr '\\0' a; echo END",
    ]);
    // Never answers WantSnapshot: as when the client cannot encode one.
    let mut seen = Vec::new();
    while !contains(&seen, "END") {
        if let HolderMsg::Output { id: i, bytes, .. } = c.recv().0
            && i == id
        {
            seen.extend_from_slice(&bytes);
        }
    }
    assert_eq!(seen.iter().filter(|&&b| b == b'a').count(), 100000);
}

#[test]
fn a_cut_tail_starts_where_a_fresh_parser_starts_clean() {
    let (_dir, path) = start(Config {
        tail_cap: 4096,
        snapshot_at: 1024,
        ..Config::default()
    });
    let mut first = TestClient::connect(&path);
    // A 6000-byte OSC 52 ended by BEL, then text: the cap cuts inside the OSC payload.
    let (id, _fd) = first.spawn(&[
        "sh",
        "-c",
        "printf '\\033]52;c;'; head -c 6000 /dev/zero | tr '\\0' A; printf '\\007'; head -c 3000 /dev/zero | tr '\\0' b; echo END; exec sleep 100",
    ]);
    let mut seen = Vec::new();
    while !contains(&seen, "END") {
        if let HolderMsg::Output { id: i, bytes, .. } = first.recv().0
            && i == id
        {
            seen.extend_from_slice(&bytes);
        }
    }
    drop(first);

    let mut second = TestClient::connect(&path);
    wait_for_orphans(&mut second);
    second.send(ClientMsg::Attach { id });
    let (HolderMsg::Attached { snapshot, tail, .. }, _) = second.recv() else {
        panic!("not attached")
    };
    assert!(snapshot.is_empty());
    assert!(
        tail.starts_with(b"b"),
        "tail starts with {:?}",
        String::from_utf8_lossy(&tail[..16])
    );
}

#[test]
fn orphan_blocks_the_child_at_the_tail_cap_and_loses_nothing() {
    let cap = 4096;
    let (dir, path) = start(Config {
        tail_cap: cap,
        snapshot_at: 1024,
        ..Config::default()
    });
    let done = dir.path().join("done");
    let script = format!(
        "head -c 100000 /dev/zero | tr '\\0' a; touch {}; exec cat",
        done.display()
    );
    let mut first = TestClient::connect(&path);
    let (id, _fd) = first.spawn(&["sh", "-c", &script]);
    drop((first, _fd));

    assert!(
        !wait_for(|| done.exists(), Duration::from_secs(1)),
        "child was not blocked"
    );
    let mut second = TestClient::connect(&path);
    wait_for_orphans(&mut second);
    second.send(ClientMsg::Attach { id });
    let (
        HolderMsg::Attached {
            offset: 0, tail, ..
        },
        _,
    ) = second.recv()
    else {
        panic!("not attached")
    };
    assert!(tail.len() <= cap, "tail {} over cap", tail.len());
    let end = tail.len() as u64;
    second.send(ClientMsg::Snapshot {
        id,
        offset: end,
        blob: Vec::new(),
    });
    let mut count = tail.len();
    let all = second.read_until(id, end, Vec::new(), |s| count + s.len() >= 100000);
    count += all.len();
    assert_eq!(count, 100000);
    assert!(wait_for(|| done.exists(), TIMEOUT));
}

#[test]
fn close_hangs_up_the_child() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&["sh", "-c", "echo pid=$$; exec sleep 100"]);
    let seen = c.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
    let text = String::from_utf8(seen).unwrap();
    let pid = text.trim().strip_prefix("pid=").unwrap().to_string();
    c.send(ClientMsg::Close { id });
    drop(_fd);
    assert!(
        wait_for(|| !exists(&pid), TIMEOUT),
        "child {pid} still exists"
    );
}

#[test]
fn close_holds_when_the_client_hangs_up_with_unread_output() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&["sh", "-c", "echo pid=$$; exec yes"]);
    let seen = c.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
    let text = String::from_utf8(seen).unwrap();
    let pid = text
        .lines()
        .next()
        .unwrap()
        .strip_prefix("pid=")
        .unwrap()
        .to_string();
    let unread = || {
        let mut b = [MaybeUninit::uninit(); 1];
        rustix::net::recv(&c.stream, &mut b, RecvFlags::PEEK | RecvFlags::DONTWAIT).is_ok()
    };
    assert!(wait_for(unread, TIMEOUT));
    c.send(ClientMsg::Close { id });
    drop(c);
    assert!(
        wait_for(|| !exists(&pid), TIMEOUT),
        "child {pid} still exists"
    );
}

#[test]
fn close_holds_when_the_client_hangs_up_during_a_flood() {
    let (_dir, path) = start(Config::default());
    let mut pids = Vec::new();
    for _ in 0..40 {
        let mut c = TestClient::connect(&path);
        let (id, _fd) = c.spawn(&["sh", "-c", "echo pid=$$; exec yes"]);
        let seen = c.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
        let text = String::from_utf8(seen).unwrap();
        pids.push(
            text.lines()
                .next()
                .unwrap()
                .strip_prefix("pid=")
                .unwrap()
                .to_string(),
        );
        c.send(ClientMsg::Close { id });
        drop(c);
    }
    for pid in pids {
        assert!(
            wait_for(|| !exists(&pid), TIMEOUT),
            "child {pid} still exists"
        );
    }
}

#[test]
fn close_after_the_shell_exited_hangs_up_its_background_jobs() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "bash",
        "-c",
        "set -m; sleep 100 & echo sh=$$ job=$!; exit 0",
    ]);
    let seen = c.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
    let text = String::from_utf8(seen).unwrap();
    let mut words = text.split_whitespace();
    let sh = words.next().unwrap().strip_prefix("sh=").unwrap().to_string();
    let job = words.next().unwrap().strip_prefix("job=").unwrap().to_string();
    assert!(wait_for(|| !exists(&sh), TIMEOUT), "shell {sh} not reaped");
    assert!(exists(&job));
    c.send(ClientMsg::Close { id });
    assert!(
        wait_for(|| !exists(&job), TIMEOUT),
        "background job {job} outlived the closed session"
    );
}

#[test]
fn close_kills_a_child_that_ignores_sighup() {
    let (_dir, path) = start(Config {
        close_grace: Duration::from_millis(100),
        ..Config::default()
    });
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&["sh", "-c", "trap '' HUP; echo pid=$$; exec sleep 100"]);
    let seen = c.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
    let text = String::from_utf8(seen).unwrap();
    let pid = text.trim().strip_prefix("pid=").unwrap().to_string();
    c.send(ClientMsg::Close { id });
    assert!(
        wait_for(|| !exists(&pid), TIMEOUT),
        "child {pid} ignored SIGHUP and still exists"
    );
}

#[test]
fn relaunch_runs_only_for_orphaned_running_sessions() {
    let dir = tempfile::tempdir().unwrap();
    let marker = dir.path().join("relaunched");
    let relaunch = Some(vec!["touch".to_string(), marker.display().to_string()]);
    let config = || Config {
        relaunch: relaunch.clone(),
        relaunch_delay: Duration::from_millis(20),
        ..Config::default()
    };

    let (_d1, closed_path) = start(config());
    let mut c = TestClient::connect(&closed_path);
    let (id, _fd) = c.spawn(&["cat"]);
    c.send(ClientMsg::Close { id });
    c.send(ClientMsg::List);
    assert_eq!(c.recv().0, HolderMsg::Orphans { ids: vec![] });
    drop(c);
    assert!(
        !wait_for(|| marker.exists(), Duration::from_millis(300)),
        "relaunched with no orphans"
    );

    let (_d2, crash_path) = start(config());
    let mut c = TestClient::connect(&crash_path);
    c.spawn(&["cat"]);
    drop(c);
    assert!(
        wait_for(|| marker.exists(), TIMEOUT),
        "no relaunch after a client crash"
    );
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Owner {
    Client(usize),
    Orphaned,
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Life {
    Running,
    ExitSent,
    Exited,
}

struct ModelSession {
    owner: Owner,
    life: Life,
    pid: u32,
    /// Every byte of the stream from offset 0, as the clients received it.
    history: Vec<u8>,
    tokens: Vec<u32>,
}

/// Drives random event sequences against one holder and checks its invariants after each event.
struct Model {
    path: PathBuf,
    rng: u64,
    clients: Vec<Option<(TestClient, std::collections::HashMap<u64, OwnedFd>)>>,
    observer: TestClient,
    sessions: std::collections::BTreeMap<u64, ModelSession>,
    gone: std::collections::HashSet<u64>,
    next_token: u32,
    marker: PathBuf,
    relaunches: u64,
    /// Whether a running orphan existed in each of the last few steps; a relaunch runs asynchronously.
    orphan_window: VecDeque<bool>,
}

impl Model {
    fn pick(&mut self, n: usize) -> usize {
        self.rng ^= self.rng << 13;
        self.rng ^= self.rng >> 7;
        self.rng ^= self.rng << 17;
        (self.rng % n as u64) as usize
    }

    fn choose<T: Copy>(&mut self, items: &[T]) -> Option<T> {
        (!items.is_empty()).then(|| items[self.pick(items.len())])
    }

    fn live_clients(&self) -> Vec<usize> {
        (0..self.clients.len())
            .filter(|&i| self.clients[i].is_some())
            .collect()
    }

    fn sessions_where(&self, f: impl Fn(&ModelSession) -> bool) -> Vec<u64> {
        self.sessions
            .iter()
            .filter(|(_, s)| f(s))
            .map(|(&id, _)| id)
            .collect()
    }

    fn client(&mut self, slot: usize) -> &mut TestClient {
        &mut self.clients[slot].as_mut().unwrap().0
    }

    fn owned_fd(&self, id: u64) -> &OwnedFd {
        let Owner::Client(slot) = self.sessions[&id].owner else {
            panic!("session {id} has no client")
        };
        &self.clients[slot].as_ref().unwrap().1[&id]
    }

    /// Applies a stream message to the model; returns a reply message to the caller.
    fn handle(&mut self, slot: usize, msg: HolderMsg) -> Option<HolderMsg> {
        let id = match &msg {
            HolderMsg::Output { id, .. }
            | HolderMsg::WantSnapshot { id }
            | HolderMsg::Exited { id, .. } => *id,
            _ => return Some(msg),
        };
        if self.gone.contains(&id) {
            return None;
        }
        let s = self
            .sessions
            .get_mut(&id)
            .expect("message for an unknown session");
        assert_eq!(
            s.owner,
            Owner::Client(slot),
            "session {id} message went to client {slot}"
        );
        match msg {
            HolderMsg::Output { offset, bytes, .. } => {
                assert_eq!(
                    offset,
                    s.history.len() as u64,
                    "session {id}: output gap or duplicate"
                );
                s.history.extend_from_slice(&bytes);
            }
            HolderMsg::WantSnapshot { .. } => {
                let snap = ClientMsg::Snapshot {
                    id,
                    offset: s.history.len() as u64,
                    blob: s.history.clone(),
                };
                self.client(slot).send(snap);
            }
            HolderMsg::Exited { .. } => {
                assert_eq!(s.life, Life::ExitSent, "session {id} exited unasked");
                s.life = Life::Exited;
            }
            _ => unreachable!(),
        }
        None
    }

    fn pump(&mut self, slot: usize, wait: Duration) -> Option<(HolderMsg, Option<OwnedFd>)> {
        let (msg, fd) = self.client(slot).try_recv(wait)?;
        self.handle(slot, msg).map(|m| (m, fd))
    }

    /// Handles stream messages until none arrives within `wait`.
    fn drain(&mut self, slot: usize, wait: Duration) {
        while let Some((msg, _)) = self.client(slot).try_recv(wait) {
            if let Some(reply) = self.handle(slot, msg) {
                panic!("unexpected reply {reply:?}");
            }
        }
    }

    fn reply(&mut self, slot: usize) -> (HolderMsg, Option<OwnedFd>) {
        let deadline = Instant::now() + TIMEOUT;
        loop {
            let left = deadline.saturating_duration_since(Instant::now());
            assert!(!left.is_zero(), "no reply for client {slot}");
            if let Some(r) = self.pump(slot, left) {
                return r;
            }
        }
    }

    fn pump_until(&mut self, slot: usize, what: &str, done: impl Fn(&Self) -> bool) {
        let deadline = Instant::now() + TIMEOUT;
        while !done(self) {
            assert!(Instant::now() < deadline, "timed out waiting for {what}");
            if let Some((msg, _)) = self.pump(slot, Duration::from_millis(50)) {
                panic!("unexpected reply {msg:?}");
            }
        }
    }

    fn token_counts_ok(s: &ModelSession, exact: bool) -> bool {
        s.tokens.iter().all(|t| {
            let n = s
                .history
                .windows(token(*t).len())
                .filter(|w| *w == token(*t).as_bytes())
                .count();
            if exact { n == 2 } else { n >= 2 }
        })
    }

    fn step(&mut self) {
        let clients = self.live_clients();
        let attached = self.sessions_where(|s| s.owner != Owner::Orphaned);
        let running =
            self.sessions_where(|s| s.owner != Owner::Orphaned && s.life == Life::Running);
        let orphans = self.sessions_where(|s| s.owner == Owner::Orphaned);
        match self.pick(8) {
            0 if clients.len() < 3 => {
                let c = TestClient::connect(&self.path);
                self.clients.push(Some((c, Default::default())));
            }
            1 => {
                let Some(slot) = self.choose(&clients) else {
                    return;
                };
                self.clients[slot] = None;
                for (&id, s) in self.sessions.iter_mut() {
                    if s.owner == Owner::Client(slot) {
                        s.owner = Owner::Orphaned;
                        if s.life == Life::Exited {
                            self.gone.insert(id);
                        }
                    }
                }
                self.sessions.retain(|id, _| !self.gone.contains(id));
            }
            2 => {
                let Some(slot) = self.choose(&clients) else {
                    return;
                };
                self.client(slot).send(ClientMsg::Spawn {
                    req: 1,
                    size: WinSize {
                        cols: 80,
                        rows: 24,
                        xpixel: 0,
                        ypixel: 0,
                    },
                    cwd: String::new(),
                    argv: ["sh", "-c", "echo P$$P; exec cat"]
                        .map(String::from)
                        .to_vec(),
                    env: vec!["PATH=/usr/bin:/bin".into()],
                });
                let (HolderMsg::Spawned { req: 1, id }, Some(fd)) = self.reply(slot) else {
                    panic!("spawn failed")
                };
                self.clients[slot].as_mut().unwrap().1.insert(id, fd);
                self.sessions.insert(
                    id,
                    ModelSession {
                        owner: Owner::Client(slot),
                        life: Life::Running,
                        pid: 0,
                        history: Vec::new(),
                        tokens: Vec::new(),
                    },
                );
                self.pump_until(slot, "pid line", |m| {
                    contains(&m.sessions[&id].history, "P\r\n")
                });
                let text = String::from_utf8_lossy(&self.sessions[&id].history).into_owned();
                let pid = text.split('P').nth(1).unwrap().parse().unwrap();
                self.sessions.get_mut(&id).unwrap().pid = pid;
            }
            3 | 4 => {
                let Some(id) = self.choose(&running) else {
                    return;
                };
                let t = self.next_token;
                self.next_token += 1;
                rustix::io::write(self.owned_fd(id), format!("{}\n", token(t)).as_bytes()).unwrap();
                self.sessions.get_mut(&id).unwrap().tokens.push(t);
            }
            5 => {
                let Some(id) = self.choose(&running) else {
                    return;
                };
                rustix::io::write(self.owned_fd(id), b"\x04").unwrap();
                self.sessions.get_mut(&id).unwrap().life = Life::ExitSent;
                let Owner::Client(slot) = self.sessions[&id].owner else {
                    unreachable!()
                };
                self.pump_until(slot, "exit", |m| m.sessions[&id].life == Life::Exited);
            }
            6 => {
                let (Some(id), Some(slot)) = (self.choose(&orphans), self.choose(&clients)) else {
                    return;
                };
                self.client(slot).send(ClientMsg::Attach { id });
                let (
                    HolderMsg::Attached {
                        id: i,
                        offset,
                        snapshot,
                        tail,
                    },
                    Some(fd),
                ) = self.reply(slot)
                else {
                    panic!("attach {id} failed")
                };
                assert_eq!((i, offset), (id, snapshot.len() as u64));
                let s = self.sessions.get_mut(&id).unwrap();
                let replay = [snapshot, tail].concat();
                assert!(
                    replay.starts_with(&s.history),
                    "session {id}: replay lost or changed bytes"
                );
                s.history = replay;
                s.owner = Owner::Client(slot);
                self.clients[slot].as_mut().unwrap().1.insert(id, fd);
            }
            7 => {
                let Some(id) = self.choose(&attached) else {
                    return;
                };
                let Owner::Client(slot) = self.sessions[&id].owner else {
                    unreachable!()
                };
                if self.pick(2) == 0 {
                    let blob = self.sessions[&id].history.clone();
                    self.client(slot).send(ClientMsg::Snapshot {
                        id,
                        offset: blob.len() as u64,
                        blob,
                    });
                    return;
                }
                self.client(slot).send(ClientMsg::Close { id });
                self.clients[slot].as_mut().unwrap().1.remove(&id);
                let s = self.sessions.remove(&id).unwrap();
                self.gone.insert(id);
                let pid = s.pid.to_string();
                assert!(
                    wait_for(|| !exists(&pid), TIMEOUT),
                    "Close left child {} running",
                    s.pid
                );
            }
            _ => {}
        }
    }

    /// Waits until the holder's orphan list equals the model's, and checks relaunches.
    fn check(&mut self) {
        for slot in self.live_clients() {
            self.drain(slot, Duration::from_millis(1));
        }
        let want = self.sessions_where(|s| s.owner == Owner::Orphaned);
        let deadline = Instant::now() + TIMEOUT;
        loop {
            self.observer.send(ClientMsg::List);
            let HolderMsg::Orphans { mut ids } = self.observer.recv().0 else {
                panic!("no orphan list")
            };
            ids.sort();
            if ids == want {
                break;
            }
            assert!(Instant::now() < deadline, "orphans {ids:?}, model {want:?}");
        }
        self.orphan_window.push_back(!want.is_empty());
        if self.orphan_window.len() > 5 {
            self.orphan_window.pop_front();
        }
        let n = std::fs::metadata(&self.marker).map_or(0, |m| m.len());
        if n > self.relaunches {
            assert!(
                self.orphan_window.iter().any(|&o| o),
                "relaunch without an orphan"
            );
            self.relaunches = n;
        }
    }

    /// Attaches every orphan and checks that each written line came back exactly once from the echo and once from cat.
    fn finish(&mut self) {
        if self.live_clients().is_empty() {
            self.clients
                .push(Some((TestClient::connect(&self.path), Default::default())));
        }
        let slot = self.live_clients()[0];
        for id in self.sessions_where(|s| s.owner == Owner::Orphaned) {
            self.client(slot).send(ClientMsg::Attach { id });
            let (HolderMsg::Attached { snapshot, tail, .. }, Some(fd)) = self.reply(slot) else {
                panic!("attach {id}")
            };
            let s = self.sessions.get_mut(&id).unwrap();
            let replay = [snapshot, tail].concat();
            assert!(
                replay.starts_with(&s.history),
                "session {id}: replay lost or changed bytes"
            );
            s.history = replay;
            s.owner = Owner::Client(slot);
            self.clients[slot].as_mut().unwrap().1.insert(id, fd);
        }
        for id in self.sessions_where(|_| true) {
            let Owner::Client(owner) = self.sessions[&id].owner else {
                unreachable!()
            };
            self.pump_until(owner, "every token", |m| {
                Self::token_counts_ok(&m.sessions[&id], false)
            });
        }
        for slot in self.live_clients() {
            self.drain(slot, Duration::from_millis(50));
        }
        for (id, s) in &self.sessions {
            assert!(
                Self::token_counts_ok(s, true),
                "session {id}: a line came back more than once"
            );
        }
    }
}

fn token(t: u32) -> String {
    format!("<{t}>")
}

#[test]
fn random_event_sequences_keep_the_holder_invariants() {
    let seeds: Vec<u64> = match std::env::var("PTYD_MODEL_SEED") {
        Ok(s) => vec![s.parse().unwrap()],
        Err(_) => (1..=6).collect(),
    };
    // A holder outlives its seed and may still relaunch into its directory.
    let mut dirs = Vec::new();
    for seed in seeds {
        eprintln!("PTYD_MODEL_SEED={seed}");
        let dir = tempfile::tempdir().unwrap();
        let marker = dir.path().join("relaunched");
        let (_d, path) = start(Config {
            relaunch: Some(vec![
                "sh".into(),
                "-c".into(),
                format!("echo >> {}", marker.display()),
            ]),
            relaunch_delay: Duration::from_millis(20),
            snapshot_at: 64,
            ..Config::default()
        });
        let mut m = Model {
            observer: TestClient::connect(&path),
            path,
            rng: seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1,
            clients: Vec::new(),
            sessions: Default::default(),
            gone: Default::default(),
            next_token: 0,
            marker,
            relaunches: 0,
            orphan_window: VecDeque::new(),
        };
        for _ in 0..120 {
            m.step();
            m.check();
        }
        m.finish();
        dirs.push((dir, _d));
    }
}

/// Reads `Workspaces` until one satisfies `want`; every one must keep `seq` rising and point only at known workspaces.
fn await_table(
    w: &mut TestClient,
    last_seq: &mut u64,
    what: &str,
    want: impl Fn(&[WorkspaceInfo], &[SessionInfo]) -> bool,
) {
    let deadline = Instant::now() + TIMEOUT;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        let Some((msg, _)) = w.try_recv(left) else {
            panic!("no workspace table where {what}");
        };
        if let HolderMsg::Workspaces {
            seq,
            workspaces,
            sessions,
        } = msg
        {
            assert!(seq > *last_seq, "seq went from {last_seq} to {seq}");
            *last_seq = seq;
            for s in &sessions {
                assert!(
                    s.workspace == 0 || workspaces.iter().any(|ws| ws.id == s.workspace),
                    "session {} in unknown workspace {}",
                    s.id,
                    s.workspace
                );
            }
            if want(&workspaces, &sessions) {
                return;
            }
        }
    }
}

#[test]
fn workspace_table_follows_spawn_move_detach_and_close() {
    let seeds: Vec<u64> = match std::env::var("PTYD_MODEL_SEED") {
        Ok(s) => vec![s.parse().unwrap()],
        Err(_) => (1..=4).collect(),
    };
    for seed in seeds {
        eprintln!("PTYD_MODEL_SEED={seed}");
        let (_d, path) = start(Config::default());
        let mut rng = seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1;
        let mut pick = |n: usize| {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            (rng % n as u64) as usize
        };
        let mut w = TestClient::connect(&path);
        w.send(ClientMsg::Watch);
        let mut seq = 0;
        let mut clients = [TestClient::connect(&path), TestClient::connect(&path)];
        // Model: session -> (workspace, owning client slot or None when detached); workspaces by id.
        let mut sessions: std::collections::BTreeMap<u64, (u64, Option<usize>)> =
            Default::default();
        let mut spaces: Vec<u64> = Vec::new();
        let mut fds = Vec::new();
        for step in 0..60 {
            let ids: Vec<u64> = sessions.keys().copied().collect();
            match pick(5) {
                0 => {
                    let slot = pick(2);
                    // A closed workspace leaves Exited messages queued before the Spawned reply.
                    clients[slot].send(ClientMsg::Spawn {
                        req: 9,
                        size: WinSize::default(),
                        cwd: String::new(),
                        argv: vec!["cat".into()],
                        env: vec!["PATH=/usr/bin:/bin".into()],
                    });
                    let id = loop {
                        if let (HolderMsg::Spawned { id, .. }, Some(fd)) = clients[slot].recv() {
                            fds.push(fd);
                            break id;
                        }
                    };
                    sessions.insert(id, (0, Some(slot)));
                }
                1 => {
                    w.send(ClientMsg::PutWorkspace {
                        req: step,
                        id: 0,
                        name: format!("ws{step}"),
                        root: "/tmp".into(),
                        symbol: "folder".into(),
                    });
                    let id = loop {
                        if let (HolderMsg::WorkspacePut { req, id }, _) = w.recv()
                            && req == step
                        {
                            break id;
                        }
                    };
                    spaces.push(id);
                }
                2 if !ids.is_empty() => {
                    let id = ids[pick(ids.len())];
                    let ws = if spaces.is_empty() || pick(4) == 0 {
                        0
                    } else {
                        spaces[pick(spaces.len())]
                    };
                    w.send(ClientMsg::SetWorkspace { id, workspace: ws });
                    sessions.get_mut(&id).unwrap().0 = ws;
                }
                3 if !spaces.is_empty() => {
                    let ws = spaces.remove(pick(spaces.len()));
                    w.send(ClientMsg::CloseWorkspace { id: ws });
                    sessions.retain(|_, (s, _)| *s != ws);
                }
                4 => {
                    let slot = pick(2);
                    clients[slot] = TestClient::connect(&path);
                    for (_, owner) in sessions.values_mut() {
                        if *owner == Some(slot) {
                            *owner = None;
                        }
                    }
                }
                _ => continue,
            }
            let model = sessions.clone();
            let model_spaces = spaces.clone();
            await_table(&mut w, &mut seq, &format!("step {step}"), |ws, ss| {
                ws.len() == model_spaces.len()
                    && model_spaces.iter().all(|id| ws.iter().any(|w| w.id == *id))
                    && ss.len() == model.len()
                    && ss.iter().all(|s| {
                        model.get(&s.id).is_some_and(|(ws, owner)| {
                            *ws == s.workspace && owner.is_some() == s.attached
                        })
                    })
            });
        }
    }
}

#[test]
fn workspace_table_shows_the_last_command_and_the_foreground_program() {
    let (_d, path) = start(Config::default());
    let mut w = TestClient::connect(&path);
    w.send(ClientMsg::Watch);
    let mut seq = 0;
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        r"printf '\033]133;C\007'; printf 'out\033]133;D;3\007'; exec sleep 30",
    ]);
    await_table(
        &mut w,
        &mut seq,
        "the command failed and sleep runs",
        |_, ss| {
            ss.iter().any(|s| {
                s.id == id
                    && s.command == LastCommand::Done(3)
                    && s.program == "sleep"
                    && !s.cwd.is_empty()
            })
        },
    );
}

#[test]
fn a_detached_session_waits_for_attach_and_starts_no_relaunch() {
    let dir = tempfile::tempdir().unwrap();
    let marker = dir.path().join("relaunched");
    let (_d, path) = start(Config {
        relaunch: Some(vec![
            "sh".into(),
            "-c".into(),
            format!("echo >> {}", marker.display()),
        ]),
        relaunch_delay: Duration::from_millis(20),
        ..Config::default()
    });
    let mut a = TestClient::connect(&path);
    let (id, _fd) = a.spawn(&["cat"]);
    a.send(ClientMsg::Detach { id });
    drop(a);
    let mut b = TestClient::connect(&path);
    // The hang-up is seen asynchronously; a relaunch would come 20 ms after it.
    assert!(!wait_for(|| marker.exists(), Duration::from_millis(300)));
    b.send(ClientMsg::List);
    assert!(matches!(b.recv().0, HolderMsg::Orphans { ids } if ids.is_empty()));
    b.send(ClientMsg::Attach { id });
    assert!(matches!(b.recv().0, HolderMsg::Attached { id: i, .. } if i == id));
}

/// Who sets the size, as the test's model sees it: the window or viewer `0`/`1`.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum SizeHolder {
    Window,
    Viewer(usize),
}

/// The window is recipient `None`; viewer `i` is `Some(i)`.
fn size_owner_for(holder: SizeHolder, recipient: Option<usize>) -> SizeOwner {
    match holder {
        SizeHolder::Window => SizeOwner::Window,
        SizeHolder::Viewer(i) if recipient == Some(i) => SizeOwner::You,
        SizeHolder::Viewer(_) => SizeOwner::Viewer,
    }
}

/// Every message the holder sent `c` before it answers a `Hello` sent now.
fn barrier(c: &mut TestClient) -> Vec<HolderMsg> {
    c.send(ClientMsg::Hello { version: VERSION });
    let mut got = Vec::new();
    loop {
        match c.recv().0 {
            HolderMsg::Version { .. } => return got,
            msg => got.push(msg),
        }
    }
}

/// The next message that is not a frame: a viewer that left and came back can still have frames queued.
fn recv_past_frames(c: &mut TestClient) -> HolderMsg {
    loop {
        match c.recv().0 {
            HolderMsg::Frame { .. } => {}
            msg => return msg,
        }
    }
}

/// A client that announced protocol version 3, so the holder sends it `SizeChanged`.
fn connect_v3(path: &Path) -> TestClient {
    let mut c = TestClient::connect(path);
    assert!(barrier(&mut c).is_empty());
    c
}

fn sizes_in(msgs: &[HolderMsg]) -> Vec<(WinSize, SizeOwner)> {
    msgs.iter()
        .filter_map(|m| match m {
            HolderMsg::SizeChanged { size, owner, .. } => Some((*size, *owner)),
            _ => None,
        })
        .collect()
}

fn pty_size(fd: &OwnedFd) -> WinSize {
    let w = rustix::termios::tcgetwinsize(fd).unwrap();
    WinSize {
        cols: w.ws_col,
        rows: w.ws_row,
        xpixel: w.ws_xpixel,
        ypixel: w.ws_ypixel,
    }
}

/// Seeded random joins, leaves, hang-ups, size takes and input by two viewers and the window of one `cat`
/// session. After each event: the size owner is the window or a viewing viewer; the pty has the owner's last size;
/// each party hears each size change once, with the owner as it sees it; viewer input reaches the pty and other
/// input never does; the window's session never turns orphaned.
#[test]
fn random_viewer_sequences_keep_size_and_input_invariants() {
    let seeds: Vec<u64> = match std::env::var("PTYD_MODEL_SEED") {
        Ok(s) => vec![s.parse().unwrap()],
        Err(_) => (1..=4).collect(),
    };
    for seed in seeds {
        eprintln!("PTYD_MODEL_SEED={seed}");
        let (_d, path) = start(Config::default());
        let mut window = TestClient::connect(&path);
        let (id, fd) = window.spawn(&["cat"]);
        barrier(&mut window);
        let mut rng = seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1;
        let mut next = || {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            rng
        };
        let mut viewers: [Option<TestClient>; 2] = [None, None];
        let mut viewing = [false; 2];
        let mut holder = SizeHolder::Window;
        let mut size = WinSize {
            cols: 80,
            rows: 24,
            xpixel: 0,
            ypixel: 0,
        };
        let mut seen = Vec::new();
        let mut forbidden = Vec::new();
        let mut tokens = 0u32;
        for step in 0..150 {
            let i = (next() % 2) as usize;
            let event = next() % 7;
            let pick = WinSize {
                cols: 20 + (next() % 200) as u16,
                rows: 5 + (next() % 60) as u16,
                xpixel: 0,
                ypixel: 0,
            };
            let ctx = format!("seed {seed} step {step} event {event} viewer {i}");
            if viewers[i].is_none() && event != 3 {
                viewers[i] = Some(connect_v3(&path));
            }
            // The window and the other viewers must hear this event's size change after the barrier.
            let mut size_changed = false;
            match event {
                0 => {
                    let v = viewers[i].as_mut().unwrap();
                    v.send(ClientMsg::View { id });
                    viewing[i] = true;
                    match recv_past_frames(v) {
                        HolderMsg::Viewing {
                            id: got,
                            size: s,
                            owner,
                        } => {
                            assert_eq!(
                                (got, s, owner),
                                (id, size, size_owner_for(holder, Some(i))),
                                "{ctx}"
                            );
                        }
                        other => panic!("{ctx}: expected Viewing, got {other:?}"),
                    }
                }
                1 => {
                    viewers[i].as_mut().unwrap().send(ClientMsg::Unview { id });
                    barrier(viewers[i].as_mut().unwrap());
                    viewing[i] = false;
                    if holder == SizeHolder::Viewer(i) {
                        holder = SizeHolder::Window;
                        size_changed = true;
                    }
                }
                2 => {
                    let v = viewers[i].as_mut().unwrap();
                    v.send(ClientMsg::TakeSize { id, size: pick });
                    let got = barrier(v);
                    if viewing[i] {
                        holder = SizeHolder::Viewer(i);
                        size = pick;
                        size_changed = true;
                        assert_eq!(sizes_in(&got), vec![(size, SizeOwner::You)], "{ctx}");
                    } else {
                        assert!(
                            sizes_in(&got).is_empty(),
                            "{ctx}: a non-viewer took the size"
                        );
                    }
                }
                // The holder sets the pty size; the window's take always applies, from a viewer too.
                3 => {
                    window.send(ClientMsg::TakeSize { id, size: pick });
                    holder = SizeHolder::Window;
                    size = pick;
                    size_changed = true;
                }
                // Only the owner's release hands the size back; the pty keeps its size until the window sends one.
                5 => {
                    let v = viewers[i].as_mut().unwrap();
                    v.send(ClientMsg::ReleaseSize { id });
                    let got = barrier(v);
                    if holder == SizeHolder::Viewer(i) {
                        holder = SizeHolder::Window;
                        size_changed = true;
                        assert_eq!(sizes_in(&got), vec![(size, SizeOwner::Window)], "{ctx}");
                    } else {
                        assert!(sizes_in(&got).is_empty(), "{ctx}: a release by a non-owner changed the size");
                    }
                }
                4 => {
                    tokens += 1;
                    let t = token(tokens);
                    viewers[i].as_mut().unwrap().send(ClientMsg::Input {
                        id,
                        bytes: t.clone().into_bytes(),
                    });
                    barrier(viewers[i].as_mut().unwrap());
                    if viewing[i] {
                        seen = window.read_until(id, 0, seen, |s| contains(s, &t));
                    } else {
                        forbidden.push(t);
                    }
                }
                _ => {
                    viewers[i] = None;
                    viewing[i] = false;
                    if holder == SizeHolder::Viewer(i) {
                        holder = SizeHolder::Window;
                        // The holder sees a hang-up asynchronously: wait for its word to the window.
                        let deadline = Instant::now() + TIMEOUT;
                        loop {
                            assert!(
                                Instant::now() < deadline,
                                "{ctx}: no SizeChanged after the size owner hung up"
                            );
                            match window.try_recv(Duration::from_millis(50)).map(|m| m.0) {
                                Some(HolderMsg::SizeChanged { size: s, owner, .. }) => {
                                    assert_eq!((s, owner), (size, SizeOwner::Window), "{ctx}");
                                    break;
                                }
                                Some(HolderMsg::Output { bytes, .. }) => {
                                    seen.extend_from_slice(&bytes)
                                }
                                _ => {}
                            }
                        }
                        for (j, v) in viewers.iter_mut().enumerate() {
                            if let Some(v) = v.as_mut().filter(|_| viewing[j]) {
                                assert_eq!(
                                    sizes_in(&barrier(v)),
                                    vec![(size, SizeOwner::Window)],
                                    "{ctx}"
                                );
                            }
                        }
                    }
                }
            }
            let to_window: Vec<HolderMsg> = barrier(&mut window)
                .into_iter()
                .filter(|m| match m {
                    HolderMsg::Output { bytes, .. } => {
                        seen.extend_from_slice(bytes);
                        false
                    }
                    _ => true,
                })
                .collect();
            let want: Vec<_> = if size_changed {
                vec![(size, size_owner_for(holder, None))]
            } else {
                Vec::new()
            };
            assert_eq!(
                sizes_in(&to_window),
                want,
                "{ctx}: size changes heard by the window"
            );
            if size_changed {
                for (j, v) in viewers.iter_mut().enumerate() {
                    if let Some(v) = v.as_mut().filter(|_| viewing[j] && !(matches!(event, 2 | 5) && j == i)) {
                        assert_eq!(
                            sizes_in(&barrier(v)),
                            vec![(size, size_owner_for(holder, Some(j)))],
                            "{ctx}"
                        );
                    }
                }
            }
            assert_eq!(pty_size(&fd), size, "{ctx}: pty size");
        }
        // A last token from a viewer: echo keeps input order, so a forbidden token would show before it.
        let v = viewers[0].get_or_insert_with(|| TestClient::connect(&path));
        if !viewing[0] {
            v.send(ClientMsg::View { id });
            assert!(matches!(recv_past_frames(v), HolderMsg::Viewing { .. }));
        }
        v.send(ClientMsg::Input {
            id,
            bytes: b"<end>".to_vec(),
        });
        let seen = window.read_until(id, 0, seen, |s| contains(s, "<end>"));
        for t in &forbidden {
            assert!(
                !contains(&seen, t),
                "seed {seed}: input from a non-viewer reached the pty: {t}"
            );
        }
        window.send(ClientMsg::List);
        match window.recv().0 {
            HolderMsg::Orphans { ids } => assert!(ids.is_empty(), "seed {seed}: orphans {ids:?}"),
            other => panic!("expected Orphans, got {other:?}"),
        }
    }
}

/// A client that never sent `Hello` counts as version 2: it gets no `SizeChanged`, which it could not decode.
#[test]
fn a_client_before_version_3_never_hears_size_changed() {
    let (_d, path) = start(Config::default());
    let mut window = TestClient::connect(&path);
    let (id, _fd) = window.spawn(&["cat"]);
    let mut viewer = connect_v3(&path);
    viewer.send(ClientMsg::View { id });
    assert!(matches!(viewer.recv().0, HolderMsg::Viewing { .. }));
    let size = WinSize {
        cols: 40,
        rows: 10,
        xpixel: 0,
        ypixel: 0,
    };
    viewer.send(ClientMsg::TakeSize { id, size });
    assert_eq!(
        sizes_in(&barrier(&mut viewer)),
        vec![(size, SizeOwner::You)]
    );
    viewer.send(ClientMsg::Unview { id });
    barrier(&mut viewer);
    window.send(ClientMsg::List);
    loop {
        match window.recv().0 {
            HolderMsg::Orphans { .. } => break,
            HolderMsg::SizeChanged { .. } => panic!("a version 2 client got SizeChanged"),
            _ => {}
        }
    }
}

/// The shell exits while the window is detached, so a background job keeps the pty (ChildGone). The window comes
/// back and closes the session: the viewer gets the last screen as a full frame, then Exited.
#[test]
fn a_viewer_hears_exited_when_a_close_removes_a_session_whose_shell_is_gone() {
    let (_d, path) = start(Config::default());
    let mut window = TestClient::connect(&path);
    let (id, _fd) = window.spawn(&["bash", "-c", "set -m; sleep 100 & echo sh=$$; read -r; exit 0"]);
    let seen = window.read_until(id, 0, Vec::new(), |s| contains(s, "\n"));
    let sh = String::from_utf8(seen).unwrap().trim().strip_prefix("sh=").unwrap().to_string();
    let mut viewer = connect_v3(&path);
    viewer.send(ClientMsg::View { id });
    assert!(matches!(viewer.recv().0, HolderMsg::Viewing { .. }));
    let first = loop {
        if let HolderMsg::Frame { frame, .. } = viewer.recv().0 {
            break frame.seq;
        }
    };
    viewer.send(ClientMsg::FrameAck { id, seq: first });
    window.send(ClientMsg::Detach { id });
    barrier(&mut window);
    viewer.send(ClientMsg::Input { id, bytes: b"\n".to_vec() });
    assert!(wait_for(|| !exists(&sh), TIMEOUT), "shell {sh} not reaped");
    window.send(ClientMsg::Attach { id });
    loop {
        match window.recv().0 {
            HolderMsg::Attached { .. } => break,
            HolderMsg::AttachFailed { .. } => panic!("attach failed"),
            _ => {}
        }
    }
    window.send(ClientMsg::Close { id });
    let deadline = Instant::now() + TIMEOUT;
    let mut before = None;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        match viewer.try_recv(left).map(|m| m.0) {
            Some(HolderMsg::Exited { id: i, .. }) if i == id => break,
            Some(msg) => before = Some(msg),
            None => panic!("the viewer never heard Exited"),
        }
    }
    match before {
        Some(HolderMsg::Frame { frame, .. }) => {
            assert_eq!(frame.base, 0, "the last frame must be full");
            assert_ne!(frame.seq, first, "the last frame must be new");
        }
        other => panic!("Exited came without a last frame before it: {other:?}"),
    }
}

/// A viewer's size take after the window closed the pty (the child still runs) cannot apply: the viewer hears the
/// size and owner as they stay.
#[test]
fn a_refused_take_size_answers_with_the_size_as_it_stays() {
    let (_d, path) = start(Config { close_grace: Duration::from_secs(30), ..Config::default() });
    let mut window = TestClient::connect(&path);
    let (id, _fd) = window.spawn(&["bash", "-c", "trap '' HUP; echo up; exec sleep 100"]);
    window.read_until(id, 0, Vec::new(), |s| contains(s, "up"));
    let mut viewer = connect_v3(&path);
    viewer.send(ClientMsg::View { id });
    assert!(matches!(viewer.recv().0, HolderMsg::Viewing { .. }));
    window.send(ClientMsg::Close { id });
    barrier(&mut window);
    let size = WinSize { cols: 40, rows: 10, xpixel: 0, ypixel: 0 };
    viewer.send(ClientMsg::TakeSize { id, size });
    assert_eq!(sizes_in(&barrier(&mut viewer)), vec![(WinSize::default(), SizeOwner::Window)]);
}

struct FrameViewer {
    c: TestClient,
    screen: andromeda_ptyd::frame::Screen,
    applied: u64,
    /// The frame applied but not acknowledged yet.
    unacked: Option<u64>,
}

impl FrameViewer {
    fn join(path: &Path, id: u64) -> Self {
        let mut c = connect_v3(path);
        c.send(ClientMsg::View { id });
        assert!(matches!(c.recv().0, HolderMsg::Viewing { .. }));
        FrameViewer { c, screen: Default::default(), applied: 0, unacked: None }
    }

    fn on_frame(&mut self, id: u64, frame: andromeda_ptyd::frame::Frame, ack: bool, ctx: &str) {
        assert!(self.unacked.is_none(), "{ctx}: a second frame came before the ack");
        assert!(self.screen.apply(&frame, self.applied), "{ctx}: frame {} on the wrong base", frame.seq);
        assert!(self.screen.rows > 0 && self.screen.cols > 0, "{ctx}: frame {} shows an empty screen", frame.seq);
        self.applied = frame.seq;
        if ack {
            self.c.send(ClientMsg::FrameAck { id, seq: frame.seq });
        } else {
            self.unacked = Some(frame.seq);
        }
    }

    fn ack(&mut self, id: u64) {
        if let Some(seq) = self.unacked.take() {
            self.c.send(ClientMsg::FrameAck { id, seq });
        }
    }

    /// Applies the frames that came; acknowledges each now or leaves it pending.
    fn pump(&mut self, id: u64, ack: bool, ctx: &str) {
        while let Some((msg, _)) = self.c.try_recv(Duration::from_millis(1)) {
            if let HolderMsg::Frame { id: i, frame } = msg
                && i == id
            {
                self.on_frame(id, frame, ack, ctx);
            }
        }
    }

    /// Acknowledges every frame until a row of the viewer's screen contains `needle`.
    fn until_shows(&mut self, id: u64, needle: &str, ctx: &str) {
        self.ack(id);
        let deadline = Instant::now() + TIMEOUT;
        while !shows(&self.screen, needle) {
            let left = deadline.saturating_duration_since(Instant::now());
            match self.c.try_recv(left) {
                Some((HolderMsg::Frame { id: i, frame }, _)) if i == id => self.on_frame(id, frame, true, ctx),
                Some(_) => {}
                None => panic!("{ctx}: the viewer never showed {needle:?}\nviewer {:?}", self.screen),
            }
        }
    }

    /// Acknowledges every frame until the viewer shows `want`.
    fn converge(&mut self, id: u64, want: &andromeda_ptyd::frame::Screen, ctx: &str) {
        self.ack(id);
        let deadline = Instant::now() + TIMEOUT;
        while &self.screen != want {
            let left = deadline.saturating_duration_since(Instant::now());
            match self.c.try_recv(left) {
                Some((HolderMsg::Frame { id: i, frame }, _)) if i == id => self.on_frame(id, frame, true, ctx),
                Some(_) => {}
                None => panic!("{ctx}: the viewer never reached the screen\nviewer {:?}\nwant {want:?}", self.screen),
            }
        }
    }
}

/// Seeded output, joins, leaves, crashes, held acks, resizes and checks on one raw `cat` session. A viewer never
/// gets a second frame before it acknowledges the first, each frame applies on the frame before it, and at a
/// check every viewer reaches the screen of a reference engine fed the window's output.
#[test]
fn random_viewer_frame_sequences_reach_the_output_screen() {
    use andromeda_ptyd::engine::Engine;
    let pieces: [&[u8]; 9] = [
        b"line\r\n",
        b"\x1b[32mgreen\x1b[0m ",
        b"\x1b[2J\x1b[H",
        b"\x1b[?1049h",
        b"\x1b[?1049l",
        b"\x1b[5;3Hx\x1b[K",
        "漢字e\u{301}".as_bytes(),
        b"\x1b]2;title\x07",
        b"\x1b[?25l",
    ];
    let seeds: Vec<u64> = match std::env::var("PTYD_MODEL_SEED") {
        Ok(s) => vec![s.parse().unwrap()],
        Err(_) => (1..=4).collect(),
    };
    for seed in seeds {
        eprintln!("PTYD_MODEL_SEED={seed}");
        let mut r = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15);
        let mut next = move || {
            r ^= r << 13;
            r ^= r >> 7;
            r ^= r << 17;
            r
        };
        let (_d, path) = start(Config::default());
        let mut window = TestClient::connect(&path);
        let (id, fd) = window.spawn(&["sh", "-c", "stty raw -echo; echo ready; exec cat"]);
        let mut seen = window.read_until(id, 0, Vec::new(), |s| contains(s, "ready\n"));
        let mut reference = Engine::start(&[], pty_size(&fd), &seen, [], 0, || false).unwrap();
        let (mut fed, mut total) = (seen.len(), seen.len());
        let mut viewers: Vec<FrameViewer> = Vec::new();
        for step in 0..80 {
            let ctx = format!("seed {seed} step {step}");
            match next() % 8 {
                0..=2 => {
                    let p = pieces[(next() % pieces.len() as u64) as usize];
                    let lines = b"long line\r\n".repeat((next() % 40) as usize);
                    for bytes in [p, &lines[..]] {
                        rustix::io::write(&fd, bytes).unwrap();
                        total += bytes.len();
                    }
                }
                3 if viewers.len() < 3 => viewers.push(FrameViewer::join(&path, id)),
                4 if !viewers.is_empty() => {
                    let mut v = viewers.remove((next() % viewers.len() as u64) as usize);
                    if next() % 2 == 0 {
                        v.c.send(ClientMsg::Unview { id });
                        barrier(&mut v.c);
                    }
                }
                5 => {
                    seen = window.read_until(id, 0, seen, |s| s.len() == total);
                    reference.write(&seen[fed..]);
                    fed = seen.len();
                    let size = WinSize { cols: 20 + (next() % 60) as u16, rows: 5 + (next() % 30) as u16, xpixel: 0, ypixel: 0 };
                    rustix::termios::tcsetwinsize(
                        &fd,
                        rustix::termios::Winsize { ws_row: size.rows, ws_col: size.cols, ws_xpixel: 0, ws_ypixel: 0 },
                    )
                    .unwrap();
                    window.send(ClientMsg::TakeSize { id, size });
                    reference.resize(size);
                    // The holder reads the pty size when output or a take comes, so it cannot see a size that a
                    // second resize replaced before either; a program redraws on SIGWINCH, as this byte stands for.
                    rustix::io::write(&fd, b".").unwrap();
                    total += 1;
                }
                6 => {
                    seen = window.read_until(id, 0, seen, |s| s.len() == total);
                    reference.write(&seen[fed..]);
                    fed = seen.len();
                    let want = reference.screen().clone();
                    for v in &mut viewers {
                        v.converge(id, &want, &ctx);
                    }
                }
                _ => {
                    for v in &mut viewers {
                        let ack = next() % 2 == 0;
                        v.pump(id, ack, &ctx);
                    }
                }
            }
        }
        seen = window.read_until(id, 0, seen, |s| s.len() == total);
        reference.write(&seen[fed..]);
        let want = reference.screen().clone();
        for v in &mut viewers {
            v.converge(id, &want, &format!("seed {seed} end"));
        }
    }
}

/// Output throughput to the window of 64 MB of text, alone and with a viewer that acknowledges every frame. Budget:
/// the viewer costs the window no throughput that matters (the engine parses in the holder loop).
#[test]
#[ignore = "measure: cargo test --release --test holder -- --ignored --nocapture throughput"]
fn throughput_to_the_window_with_and_without_a_viewer() {
    for with_viewer in [false, true] {
        let mut best = f64::MAX;
        for _ in 0..3 {
            let (_d, path) = start(Config::default());
            let mut window = TestClient::connect(&path);
            let (id, _fd) = window.spawn(&["sh", "-c", "read -r _; yes 'some text in a line that fills it' | head -c 64000000"]);
            let viewer = with_viewer.then(|| {
                let mut v = FrameViewer::join(&path, id);
                std::thread::spawn(move || {
                    let mut frames = 0u32;
                    loop {
                        match v.c.recv().0 {
                            HolderMsg::Frame { id: i, frame } if i == id => {
                                v.on_frame(id, frame, true, "throughput");
                                frames += 1;
                            }
                            HolderMsg::Exited { .. } => return frames,
                            _ => {}
                        }
                    }
                })
            });
            let t = Instant::now();
            rustix::io::write(&_fd, b"go\n").unwrap();
            let mut got = 0u64;
            loop {
                match window.recv().0 {
                    HolderMsg::Output { bytes, .. } => got += bytes.len() as u64,
                    HolderMsg::Exited { .. } => break,
                    HolderMsg::WantSnapshot { .. } => {}
                    _ => {}
                }
            }
            best = best.min(t.elapsed().as_secs_f64());
            if let Some(v) = viewer {
                println!("frames: {}", v.join().unwrap());
            }
            assert!(got > 60_000_000, "got {got}");
        }
        println!("viewer {with_viewer}: best {:.0} MB/s", 64.0 / best);
    }
}

/// After a flood the child prints a last line and exits: the window's output and the viewer's last frame before
/// Exited both show it.
#[test]
fn a_viewers_last_frame_shows_the_last_output() {
    for round in 0..10 {
        let (_d, path) = start(Config::default());
        let mut window = TestClient::connect(&path);
        let script = "read -r _; head -c 3000000 /dev/zero | tr '\\0' x | fold -w 70; echo; echo THE-END";
        let (id, fd) = window.spawn(&["sh", "-c", script]);
        let mut viewer = FrameViewer::join(&path, id);
        let drain = std::thread::spawn(move || {
            let mut seen = Vec::new();
            loop {
                match window.recv().0 {
                    HolderMsg::Output { bytes, .. } => seen.extend_from_slice(&bytes),
                    HolderMsg::Exited { .. } => return contains(&seen, "THE-END"),
                    _ => {}
                }
            }
        });
        rustix::io::write(&fd, b"\n").unwrap();
        let ctx = format!("round {round}");
        let deadline = Instant::now() + TIMEOUT;
        loop {
            let left = deadline.saturating_duration_since(Instant::now());
            match viewer.c.try_recv(left).map(|m| m.0) {
                Some(HolderMsg::Frame { frame, .. }) => {
                    viewer.unacked = None;
                    viewer.on_frame(id, frame, true, &ctx);
                }
                Some(HolderMsg::Exited { .. }) => break,
                Some(_) => {}
                None => panic!("{ctx}: no Exited"),
            }
        }
        let window_saw = drain.join().unwrap();
        let shows = viewer.screen.lines.iter().any(|l| l.runs.iter().any(|r| r.text.contains("THE-END")));
        let tail: Vec<String> =
            viewer.screen.lines.iter().rev().take(3).map(|l| l.runs.iter().map(|r| r.text.as_str()).collect()).collect();
        assert!(window_saw, "{ctx}: the window lost the last output");
        assert!(shows, "{ctx}: the last frame lacks the last output; bottom {tail:?}");
    }
}

/// A viewer that leaves while its ended session's engine settles gets nothing more for it: after the answer to a
/// later View, no Frame or Exited for that session arrives.
#[test]
fn a_viewer_that_leaves_an_ending_session_hears_nothing_more() {
    for round in 0..10 {
        let ctx = format!("round {round}");
        let (_d, path) = start(Config::default());
        let mut window = TestClient::connect(&path);
        let script = "read -r _; head -c 3000000 /dev/zero | tr '\\0' x | fold -w 70; echo THE-END";
        let (id, fd) = window.spawn(&["sh", "-c", script]);
        let mut viewer = FrameViewer::join(&path, id);
        rustix::io::write(&fd, b"\n").unwrap();
        while !matches!(window.recv().0, HolderMsg::Exited { .. }) {}
        viewer.c.send(ClientMsg::Unview { id });
        viewer.c.send(ClientMsg::View { id });
        let mut answered = false;
        while let Some((msg, _)) = viewer.c.try_recv(Duration::from_millis(500)) {
            match msg {
                HolderMsg::ViewFailed { id: i } if i == id => answered = true,
                HolderMsg::Frame { id: i, .. } | HolderMsg::Exited { id: i, .. } if i == id && answered => {
                    panic!("{ctx}: a message for the session after the viewer left")
                }
                _ => {}
            }
        }
        assert!(answered, "{ctx}: no answer to the View");
    }
}

/// A viewer's raw input, keys and pastes reach the pty in the order sent, though keys and pastes wait for the
/// engine (here still starting); an unsafe paste is refused with `PasteUnsafe` and sends nothing; History answers
/// with scrollback rows.
#[test]
fn viewer_input_keeps_its_order_through_the_engine() {
    let (_d, path) = start(Config::default());
    let mut window = TestClient::connect(&path);
    let script = "for i in $(seq 0 59); do echo row$i; done; stty raw -echo; head -c 6; echo; echo DONE; sleep 5";
    let (id, _fd) = window.spawn(&["sh", "-c", script]);
    let mut seen = Vec::new();
    while !contains(&seen, "row59") {
        if let HolderMsg::Output { bytes, .. } = window.recv().0 {
            seen.extend_from_slice(&bytes);
        }
    }
    let mut viewer = FrameViewer::join(&path, id);
    let key = |text: &str| ClientMsg::Key { id, key: 21, mods: 0, action: 1, text: text.into() };
    viewer.c.send(ClientMsg::Input { id, bytes: b"a".to_vec() });
    viewer.c.send(key("b"));
    viewer.c.send(ClientMsg::Input { id, bytes: b"c".to_vec() });
    viewer.c.send(ClientMsg::Paste { id, text: b"x\ny".to_vec(), force: false });
    viewer.c.send(ClientMsg::Paste { id, text: b"de".to_vec(), force: false });
    viewer.c.send(ClientMsg::Input { id, bytes: b"f".to_vec() });
    viewer.c.send(ClientMsg::History { id, from: 0, count: 3 });
    let (mut refused, mut history) = (false, None);
    let deadline = Instant::now() + TIMEOUT;
    while !(contains(&seen, "DONE") && refused && history.is_some()) {
        assert!(Instant::now() < deadline, "no DONE, PasteUnsafe or History: {:?}", String::from_utf8_lossy(&seen));
        while let Some((msg, _)) = window.try_recv(Duration::from_millis(5)) {
            if let HolderMsg::Output { bytes, .. } = msg {
                seen.extend_from_slice(&bytes);
            }
        }
        while let Some((msg, _)) = viewer.c.try_recv(Duration::from_millis(5)) {
            match msg {
                HolderMsg::PasteUnsafe { id: i } if i == id => refused = true,
                HolderMsg::History { id: i, from, lines, .. } if i == id => history = Some((from, lines)),
                _ => {}
            }
        }
    }
    assert!(contains(&seen, "abcdef"), "input out of order: {:?}", String::from_utf8_lossy(&seen));
    let (from, lines) = history.unwrap();
    let text: Vec<String> = lines.iter().map(|l| l.runs.iter().map(|r| r.text.as_str()).collect()).collect();
    assert_eq!((from, text), (0, vec!["row0".to_string(), "row1".into(), "row2".into()]));
}

/// A viewer that leaves while its paste waits for the starting engine: the paste and the raw byte behind it are
/// dropped with `InputDropped`, and the byte never reaches the pty alone.
#[test]
fn input_dropped_at_unview_is_reported_and_keeps_its_order() {
    let (_d, path) = start(Config::default());
    let mut window = TestClient::connect(&path);
    let script = "head -c 3000000 /dev/zero | tr '\\0' x; echo; echo READY; stty raw -echo; head -c 3; echo; echo END";
    let (id, fd) = window.spawn(&["sh", "-c", script]);
    let mut seen = Vec::new();
    while !contains(&seen, "READY") {
        if let HolderMsg::Output { bytes, .. } = window.recv().0 {
            seen.extend_from_slice(&bytes);
        }
    }
    let mut viewer = FrameViewer::join(&path, id);
    viewer.c.send(ClientMsg::Paste { id, text: b"zz".to_vec(), force: false });
    viewer.c.send(ClientMsg::Input { id, bytes: b"q".to_vec() });
    viewer.c.send(ClientMsg::Unview { id });
    let mut dropped = 0;
    while let Some((msg, _)) = viewer.c.try_recv(Duration::from_millis(300)) {
        if matches!(msg, HolderMsg::InputDropped { id: i, .. } if i == id) {
            dropped += 1;
        }
    }
    rustix::io::write(&fd, b"abc").unwrap();
    let mut tail = Vec::new();
    while !contains(&tail, "END") {
        if let HolderMsg::Output { bytes, .. } = window.recv().0 {
            tail.extend_from_slice(&bytes);
        }
    }
    let tail = String::from_utf8_lossy(&tail).replace("\r\n", "\n");
    match dropped {
        0 => assert!(tail.contains("zzq"), "input lost without InputDropped: {tail:?}"),
        2 => assert!(tail.contains("abc"), "dropped input reached the pty: {tail:?}"),
        n => panic!("{n} InputDropped for 2 inputs: {tail:?}"),
    }
}

#[test]
fn child_env_names_its_session() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    c.spawn(&["sh", "-c", "exec sleep 30"]);
    let (id, _fd) = c.spawn(&["sh", "-c", r#"printf 'S=%s.' "$ANDROMEDA_TERM_SESSION"; exec sleep 30"#]);
    let seen = c.read_until(id, 0, Vec::new(), |b| contains(b, "."));
    assert!(contains(&seen, &format!("S={id}.")), "{:?}", String::from_utf8_lossy(&seen));
}

/// Each ended command reaches a version 3 watcher with its own run time, also when one output chunk ends one command
/// and starts the next (D ends with ST here); a watcher before version 3 gets none.
#[test]
fn command_done_reports_each_command_with_its_run_time() {
    let (_dir, path) = start(Config::default());
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    let mut old = TestClient::connect(&path);
    old.send(ClientMsg::Watch);
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        concat!(
            r"printf '\033]133;C\007'; sleep 0.3; printf '\033]133;D;3\033\\\033]133;C\007'; sleep 0.3; ",
            r"printf '\033]133;D\007\033]133;C\007'; sleep 0.3; printf '\033]133;C\007\033]133;D;5\007\033]133;D;6\007'; exec sleep 30",
        ),
    ]);
    let mut done = Vec::new();
    let deadline = Instant::now() + Duration::from_secs(10);
    while done.len() < 3 {
        assert!(Instant::now() < deadline, "CommandDone so far: {done:?}");
        if let Some((HolderMsg::CommandDone { id: i, exit, duration_ms }, _)) = w.try_recv(Duration::from_millis(100))
            && i == id
        {
            done.push((exit, duration_ms));
        }
    }
    // A nested start restarts the time: the inner end reports, the outer end has no running command.
    assert_eq!(done.iter().map(|d| d.0).collect::<Vec<_>>(), [3, 0, 5]);
    assert!(done[..2].iter().all(|d| d.1 >= 250) && done[2].1 < 250, "run times {done:?}");
    while let Some((msg, _)) = w.try_recv(Duration::from_millis(200)) {
        assert!(!matches!(msg, HolderMsg::CommandDone { .. }), "after the nested end: {msg:?}");
    }
    while let Some((msg, _)) = old.try_recv(Duration::from_millis(100)) {
        assert!(!matches!(msg, HolderMsg::CommandDone { .. }), "a version 2 watcher got {msg:?}");
    }
}

/// A watcher that stops reading is dropped once its queue is full, so command ends cannot grow the holder's memory.
#[test]
fn a_watcher_that_stops_reading_is_dropped() {
    let (_dir, path) = start(Config { client_queue_cap: 4096, ..Config::default() });
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        r"i=0; while [ $i -lt 40000 ]; do printf '\033]133;C\007\033]133;D\007'; i=$((i+1)); done; printf END; exec sleep 30",
    ]);
    c.read_until(id, 0, Vec::new(), |b| contains(b, "END"));
    w.stream.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    let mut chunk = [0u8; 65536];
    loop {
        match std::io::Read::read(&mut w.stream, &mut chunk) {
            Ok(0) => break,
            Ok(_) => {}
            Err(e) => panic!("the stuck watcher still has its connection: {e}"),
        }
    }
}

#[test]
fn hello_below_the_oldest_version_ends_the_connection() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    c.send(ClientMsg::Hello { version: 1 });
    c.stream.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    assert_eq!(std::io::Read::read(&mut c.stream, &mut [0u8; 64]).unwrap(), 0);
}

/// A program's root OSC 7501 report reaches a watcher with no viewer and no window reading the output; a report
/// for a child id leaves the root alone, and a clear removes it.
#[test]
fn program_status_reaches_a_watcher_without_a_viewer() {
    let (_dir, path) = start(Config::default());
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        concat!(
            r"sleep 0.3; printf '\033]7501;state=working:progress=40:app=cargo\007'; sleep 0.3; ",
            r"printf '\033]7501;state=done:id=sub\033\\'; sleep 0.3; printf '\033]7501;state=blocked:kind=permission:msg=UGxhbg==\033\\'; ",
            r"sleep 0.3; printf '\033]7501;state=clear:id=sub\007'; sleep 0.3; printf '\033]7501;state=clear\007'; exec sleep 30",
        ),
    ]);
    let status = |sessions: &[SessionInfo]| sessions.iter().find(|s| s.id == id).map(|s| s.status.clone());
    let mut seq = 0;
    await_table(&mut w, &mut seq, "working", |_, s| {
        status(s)
            == Some(Some(Status {
                state: State::Working { progress: Some(40) },
                app: Some("cargo".into()),
                title: None,
                msg: None,
            }))
    });
    let blocked = Some(Some(Status {
        state: State::Blocked { kind: Some(Kind::Permission), progress: None },
        app: None,
        title: None,
        msg: Some("Plan".into()),
    }));
    await_table(&mut w, &mut seq, "blocked", |_, s| {
        let now = status(s);
        assert!(matches!(&now, Some(Some(st)) if st.app.is_some() || now == blocked), "a child id report changed the root: {now:?}");
        now == blocked
    });
    await_table(&mut w, &mut seq, "cleared", |_, s| {
        let now = status(s);
        assert!(now == blocked || now == Some(None), "a child id report changed the root: {now:?}");
        now == Some(None)
    });
}

/// The holder answers a `?` query on the pty with the same terminator, so a program finds that status works.
#[test]
fn program_status_query_gets_its_reply() {
    let (_dir, path) = start(Config::default());
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        r"stty -echo -icanon; printf '\033]7501;?\007'; printf 'GOT[%s]' $(head -c 79 | tr -d '\033\007'); exec sleep 30",
    ]);
    let seen = c.read_until(id, 0, Vec::new(), |b| contains(b, "]GOT[") || contains(b, "auth]"));
    assert!(
        contains(&seen, "GOT[]7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth]"),
        "{:?}",
        String::from_utf8_lossy(&seen)
    );
}

/// The mark scanner finds the same marks however the stream is cut; an over-long status body is dropped up to its
/// end, and an ESC that breaks a sequence starts the next.
#[test]
fn marks_do_not_depend_on_chunk_cuts() {
    let long = format!("\x1b]7501;state=idle:{}\x07", "x".repeat(4077));
    let stream = [
        "\x1b]133;C\x07out\x1b]7501;state=working\x1b\\",
        &long,
        "\x1b]133;D;2\x1b]7501;?\x07\x1b]75\x1b]7501;state=error\x07\x1b]7501;state=bogus\x07\x1b]133;D\x07",
        "\x1b]7501;?\x18\x07\x1b]133;A\x07\x1b]7501;st\x0eate=done\x07\x1bc",
    ]
    .concat();
    let marks = |cuts: usize| {
        let mut parser = MarkParser::default();
        let (mut got, mut base) = (Vec::new(), 0);
        for chunk in stream.as_bytes().chunks(cuts) {
            parser.feed(chunk, |i, m| got.push((base + i, m)));
            base += chunk.len();
        }
        got
    };
    let set = |state| Mark::Status(Report::Set { id: String::new(), status: Status { state, app: None, title: None, msg: None } }, Terminator::St);
    let want = vec![
        Mark::Command(LastCommand::Running),
        set(State::Working { progress: None }),
        Mark::Command(LastCommand::Done(2)),
        Mark::Status(Report::Query, Terminator::Bel),
        Mark::Status(Report::Set { id: String::new(), status: Status { state: State::Error, app: None, title: None, msg: None } }, Terminator::Bel),
        Mark::Command(LastCommand::Done(0)),
        Mark::Prompt,
        Mark::Status(Report::Set { id: String::new(), status: Status { state: State::Done, app: None, title: None, msg: None } }, Terminator::Bel),
        Mark::Reset,
    ];
    let whole = marks(stream.len());
    assert_eq!(whole.iter().map(|(_, m)| m.clone()).collect::<Vec<_>>(), want);
    // Each mark's position is the byte that completes it: the C of the first mark.
    assert_eq!(whole[0].0, "\x1b]133;".len());
    for cuts in [1, 2, 3, 7, 64, 4096] {
        assert_eq!(marks(cuts), whole, "chunks of {cuts}");
    }
}

/// A program that changes its status on every line sends a table at most every 100 ms, and the last table holds
/// its last status.
#[test]
fn status_floods_are_paced() {
    let (_dir, path) = start(Config::default());
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    let mut c = TestClient::connect(&path);
    let (id, _fd) = c.spawn(&[
        "sh",
        "-c",
        r"i=0; while [ $i -lt 3000 ]; do printf '\033]7501;state=working:progress=%d\007\n' $((i % 100)); i=$((i+1)); done; printf '\033]7501;state=done\007'; exec sleep 30",
    ]);
    let started = Instant::now();
    let (mut tables, mut last) = (0, None);
    while last != Some(State::Done) {
        assert!(started.elapsed() < TIMEOUT, "last status {last:?}");
        if let Some((HolderMsg::Workspaces { sessions, .. }, _)) = w.try_recv(Duration::from_millis(100)) {
            tables += 1;
            last = sessions.iter().find(|s| s.id == id).and_then(|s| s.status.as_ref()).map(|s| s.state);
        }
    }
    let allowed = 3 + started.elapsed().as_millis() / 100;
    assert!(tables <= allowed, "{tables} tables in {:?}", started.elapsed());
}

/// The next `Commands` (as (n, exit) pairs) or `Exited` (None) for a viewer that never acks its frames; `rows`
/// gets the command start each frame row names.
fn next_commands(c: &mut TestClient, rows: &mut Vec<u64>, starts: &mut Vec<u64>) -> Option<Vec<(u64, i32)>> {
    loop {
        match c.recv().0 {
            HolderMsg::Commands { list, .. } => {
                starts.extend(list.iter().filter_map(|c| c.prompt));
                return Some(list.iter().map(|&CommandEntry { n, exit, .. }| (n, exit)).collect());
            }
            HolderMsg::Frame { frame, .. } => rows.extend(frame.lines.iter().filter_map(|(_, l)| l.command)),
            HolderMsg::Exited { .. } => return None,
            _ => {}
        }
    }
}

/// A viewer gets every ended command once, numbered: the kept ones when it starts viewing, then each new one, the
/// last ones before `Exited`; frames it never acks do not hold them back. Each entry's prompt is the one its prompt
/// row names in the viewer's frame (shells send C after the newline, so the row of C is not the prompt row).
#[test]
fn viewers_get_each_ended_command_once() {
    let (_d, path) = start(Config::default());
    let mut window = TestClient::connect(&path);
    let (id, _fd) = window.spawn(&[
        "sh",
        "-c",
        concat!(
            r"printf '\033]133;A\007$ a\r\n\033]133;C\007\033]133;D;3\007\033]133;A\007$ b\r\n\033]133;C\007\033]133;D\007TWO'; read -r x; ",
            r"printf '\033]133;C\007\033]133;D;7\007'; read -r y; printf '\033]133;C\007\033]133;D;1\007'; exit 0",
        ),
    ]);
    window.read_until(id, 0, Vec::new(), |b| contains(b, "TWO"));
    let (mut rows, mut starts, mut skip) = (Vec::new(), Vec::new(), Vec::new());
    let mut first = connect_v3(&path);
    first.send(ClientMsg::View { id });
    assert_eq!(next_commands(&mut first, &mut rows, &mut starts), Some(vec![(1, 3), (2, 0)]));
    // The first frame names both start rows, whether it came before or after the list.
    let deadline = Instant::now() + TIMEOUT;
    while rows.len() < 2 {
        assert!(Instant::now() < deadline, "rows name {rows:?}");
        if let Some((HolderMsg::Frame { frame, .. }, _)) = first.try_recv(Duration::from_millis(100)) {
            rows.extend(frame.lines.iter().filter_map(|(_, l)| l.command));
        }
    }
    assert_eq!(rows, starts, "the rows name other starts than the entries");
    first.send(ClientMsg::Input { id, bytes: b"\n".to_vec() });
    assert_eq!(next_commands(&mut first, &mut skip, &mut Vec::new()), Some(vec![(3, 7)]));
    let mut late = connect_v3(&path);
    late.send(ClientMsg::View { id });
    assert_eq!(next_commands(&mut late, &mut skip, &mut Vec::new()), Some(vec![(1, 3), (2, 0), (3, 7)]));
    late.send(ClientMsg::Input { id, bytes: b"\n".to_vec() });
    for c in [&mut first, &mut late] {
        assert_eq!(next_commands(c, &mut skip, &mut Vec::new()), Some(vec![(4, 1)]));
        assert_eq!(next_commands(c, &mut skip, &mut Vec::new()), None);
    }
}

fn shows(screen: &andromeda_ptyd::frame::Screen, needle: &str) -> bool {
    screen.lines.iter().any(|l| l.runs.iter().map(|r| r.text.as_str()).collect::<String>().contains(needle))
}

/// A phone tab: the client that sent SpawnView views the new session (no fd) and gets the 80x24 grid it asked for.
fn spawn_view(path: &Path, argv: &[&str]) -> (u64, FrameViewer) {
    let mut c = connect_v3(path);
    let size = WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 };
    c.send(ClientMsg::SpawnView {
        req: 3,
        size,
        cwd: String::new(),
        argv: argv.iter().map(|s| s.to_string()).collect(),
        env: vec!["PATH=/usr/bin:/bin".into()],
        workspace: 0,
    });
    let (HolderMsg::SpawnedView { req: 3, id }, None) = c.recv() else { panic!("no SpawnedView") };
    match c.recv().0 {
        HolderMsg::Viewing { id: i, size: s, .. } => assert_eq!((i, s), (id, size)),
        other => panic!("expected Viewing, got {other:?}"),
    }
    (id, FrameViewer { c, screen: Default::default(), applied: 0, unacked: None })
}

/// A session a viewer spawned takes its input with no window; a window that attaches it later gets its output.
#[test]
fn a_spawned_viewer_types_into_its_session_and_a_window_attaches_it_later() {
    let (_d, path) = start(Config::default());
    let (id, mut viewer) = spawn_view(&path, &["sh"]);
    // The echo shows the quotes; only the command's output reads "hi".
    viewer.c.send(ClientMsg::Input { id, bytes: b"echo h''i\r".to_vec() });
    viewer.until_shows(id, "hi", "viewer");
    let mut window = TestClient::connect(&path);
    window.send(ClientMsg::Attach { id });
    let (HolderMsg::Attached { id: i, offset: 0, tail, .. }, Some(_fd)) = window.recv() else {
        panic!("the window did not attach")
    };
    assert_eq!(i, id);
    assert!(contains(&tail, "hi\r\n"), "tail {:?}", String::from_utf8_lossy(&tail));
    viewer.c.send(ClientMsg::Close { id });
    let deadline = Instant::now() + TIMEOUT;
    loop {
        match viewer.c.try_recv(deadline.saturating_duration_since(Instant::now())).map(|m| m.0) {
            Some(HolderMsg::Exited { id: i, .. }) if i == id => break,
            Some(_) => {}
            None => panic!("a viewer's Close did not end the session"),
        }
    }
    let deadline = Instant::now() + TIMEOUT;
    loop {
        match window.try_recv(deadline.saturating_duration_since(Instant::now())).map(|m| m.0) {
            Some(HolderMsg::Exited { id: i, .. }) if i == id => break,
            Some(_) => {}
            None => panic!("the window never heard that the viewer closed its session"),
        }
    }
}

/// A phone's New tab lands in the workspace it names; an id the holder does not know gives no workspace.
#[test]
fn a_spawned_view_joins_the_workspace_it_names() {
    let (_d, path) = start(Config::default());
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    w.send(ClientMsg::PutWorkspace { req: 1, id: 0, name: "a".into(), root: "/tmp".into(), symbol: "folder".into() });
    let ws = loop {
        if let (HolderMsg::WorkspacePut { req: 1, id }, _) = w.recv() {
            break id;
        }
    };
    let mut c = connect_v3(&path);
    let mut spawn = |workspace: u64, req: u32| {
        c.send(ClientMsg::SpawnView {
            req,
            size: WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 },
            cwd: String::new(),
            argv: vec!["sh".into()],
            env: vec!["PATH=/usr/bin:/bin".into()],
            workspace,
        });
        loop {
            if let (HolderMsg::SpawnedView { req: r, id }, None) = c.recv()
                && r == req
            {
                break id;
            }
        }
    };
    let named = spawn(ws, 7);
    let unknown = spawn(ws + 99, 8);
    let mut seq = 0;
    await_table(&mut w, &mut seq, "both spawned sessions have their workspace", |_, sessions| {
        let of = |id| sessions.iter().find(|s| s.id == id).map(|s| s.workspace);
        of(named) == Some(ws) && of(unknown) == Some(0)
    });
}

/// A fake `andromeda-terminal default-launch`: the shell script body runs only for that argument.
fn launch_helper(body: &str) -> (tempfile::TempDir, String) {
    use std::os::unix::fs::PermissionsExt;
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("andromeda-terminal");
    std::fs::write(&path, format!("#!/bin/sh\n[ \"$1\" = default-launch ] || exit 2\n{body}\n")).unwrap();
    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    (dir, path.to_str().unwrap().to_string())
}

fn send_spawn_view(c: &mut TestClient, argv: &[&str], env: &[&str]) {
    c.send(ClientMsg::SpawnView {
        req: 5,
        size: WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 },
        cwd: String::new(),
        argv: argv.iter().map(|s| s.to_string()).collect(),
        env: env.iter().map(|s| s.to_string()).collect(),
        workspace: 0,
    });
}

/// A phone's New tab brings no argv and no env: the session runs the helper's shell with its shell env on the base
/// env. An agent tile brings its argv and takes only the base env.
#[test]
fn a_spawn_view_without_argv_or_env_runs_the_default_launch() {
    let (_h, helper) =
        launch_helper(r"printf '%s\000' 'argv sh' 'shell-env SHELLMARK=shell' 'env PATH=/usr/bin:/bin' 'env MARK=base'");
    let (_d, path) = start(Config { launch: Some(helper), ..Config::default() });
    for (argv, want) in [(&[][..], "got-base-[shell]"), (&["sh"][..], "got-base-[]")] {
        let mut c = connect_v3(&path);
        send_spawn_view(&mut c, argv, &[]);
        let (HolderMsg::SpawnedView { req: 5, id }, None) = c.recv() else { panic!("no SpawnedView for {argv:?}") };
        let HolderMsg::Viewing { .. } = c.recv().0 else { panic!("no Viewing") };
        let mut viewer = FrameViewer { c, screen: Default::default(), applied: 0, unacked: None };
        viewer.c.send(ClientMsg::Input { id, bytes: b"echo got-$MARK-[$SHELLMARK]\r".to_vec() });
        viewer.until_shows(id, want, "viewer");
    }
}

/// A failed helper, a holder without one, and a client gone before its helper ends: no session, and the holder
/// keeps serving.
#[test]
fn a_failed_or_orphaned_default_launch_starts_no_session() {
    let (_h, failing) = launch_helper("exit 1");
    let (_d, path) = start(Config { launch: Some(failing), ..Config::default() });
    let mut c = connect_v3(&path);
    send_spawn_view(&mut c, &[], &[]);
    let (HolderMsg::SpawnFailed { req: 5, .. }, None) = c.recv() else { panic!("a failed helper gave no SpawnFailed") };

    let (_d, path) = start(Config::default());
    let mut c = connect_v3(&path);
    send_spawn_view(&mut c, &[], &["PATH=/bin"]);
    let (HolderMsg::SpawnFailed { req: 5, .. }, None) = c.recv() else { panic!("no launch gave no SpawnFailed") };

    // The first run waits for `gate` and leaves `done`; later runs print at once.
    let marks = tempfile::tempdir().unwrap();
    let (gate, done) = (marks.path().join("gate"), marks.path().join("done"));
    let (_h, gated) = launch_helper(&format!(
        "[ -e {done} ] || while [ ! -e {gate} ]; do sleep 0.01; done\n\
         printf '%s\\000' 'argv sh' 'env PATH=/usr/bin:/bin'\ntouch {done}",
        gate = gate.display(),
        done = done.display()
    ));
    let (_d, path) = start(Config { launch: Some(gated), ..Config::default() });
    let mut w = connect_v3(&path);
    w.send(ClientMsg::Watch);
    let mut gone = connect_v3(&path);
    send_spawn_view(&mut gone, &[], &[]);
    drop(gone);
    let mut c = connect_v3(&path);
    // A round trip after the hang-up: the holder has seen it before the gate opens.
    assert_eq!(wait_for_orphans_or_none(&mut c), Vec::<u64>::new());
    std::fs::write(&gate, b"").unwrap();
    let deadline = Instant::now() + TIMEOUT;
    while !done.exists() {
        assert!(Instant::now() < deadline, "the gated helper never ran");
        std::thread::sleep(Duration::from_millis(5));
    }
    send_spawn_view(&mut c, &[], &[]);
    let (HolderMsg::SpawnedView { req: 5, id }, None) = c.recv() else { panic!("no SpawnedView after an orphan") };
    assert_eq!(id, 1, "the orphaned request started a session");
    let deadline = Instant::now() + TIMEOUT;
    loop {
        match w.try_recv(deadline.saturating_duration_since(Instant::now())).map(|m| m.0) {
            Some(HolderMsg::Workspaces { sessions, .. }) if sessions.iter().any(|s| s.id == id) => {
                assert_eq!(sessions.iter().map(|s| s.id).collect::<Vec<_>>(), vec![id], "the orphan left a session");
                break;
            }
            Some(_) => {}
            None => panic!("no workspace table with session {id}"),
        }
    }
}

/// With no window, the viewer engine encodes the snapshots, so the child never blocks at the tail cap; a window
/// that attaches later restores the screen from that snapshot and a tail within the cap.
#[test]
fn a_viewed_session_without_a_window_runs_past_the_tail_cap() {
    use andromeda_ptyd::engine::Engine;
    let cap = 64 << 10;
    let (dir, path) = start(Config { tail_cap: cap, snapshot_at: 16 << 10, ..Config::default() });
    let done = dir.path().join("done");
    let script = format!("head -c 1000000 /dev/zero | tr '\\0' a; echo; echo THE-END; touch {}; exec cat", done.display());
    let (id, mut viewer) = spawn_view(&path, &["sh", "-c", &script]);
    let deadline = Instant::now() + TIMEOUT;
    while !done.exists() {
        assert!(Instant::now() < deadline, "the child blocked at the tail cap");
        viewer.pump(id, true, "flood");
    }
    viewer.until_shows(id, "THE-END", "flood");
    let mut window = TestClient::connect(&path);
    window.send(ClientMsg::Attach { id });
    let (HolderMsg::Attached { offset, snapshot, tail, .. }, Some(fd)) = window.recv() else {
        panic!("the window did not attach")
    };
    assert!(offset > 0 && !snapshot.is_empty(), "no engine snapshot (offset {offset})");
    assert!(tail.len() <= cap, "tail {} over the cap", tail.len());
    let mut restored = Engine::start(&snapshot, pty_size(&fd), &tail, [], offset, || false).unwrap();
    assert!(shows(restored.screen(), "THE-END"), "the window's restore lacks the last output");
}

/// A windowless session blocks at its tail cap while no one views it; a viewer that comes back frees it.
#[test]
fn a_windowless_session_blocked_at_the_tail_cap_runs_again_when_a_viewer_returns() {
    let cap = 64 << 10;
    let (dir, path) = start(Config { tail_cap: cap, snapshot_at: 16 << 10, ..Config::default() });
    let done = dir.path().join("done");
    let go = dir.path().join("go");
    let script = format!(
        "while [ ! -e {} ]; do sleep 0.01; done; head -c 1000000 /dev/zero | tr '\\0' a; touch {}; exec cat",
        go.display(),
        done.display()
    );
    let (id, mut viewer) = spawn_view(&path, &["sh", "-c", &script]);
    viewer.c.send(ClientMsg::Unview { id });
    barrier(&mut viewer.c);
    std::fs::write(&go, b"").unwrap();
    assert!(!wait_for(|| done.exists(), Duration::from_secs(1)), "the child was not blocked");
    let mut back = FrameViewer::join(&path, id);
    let deadline = Instant::now() + TIMEOUT;
    while !done.exists() {
        assert!(Instant::now() < deadline, "the child stayed blocked after the viewer came back");
        back.pump(id, true, "back");
    }
}

/// Not a check of its own: the agent hook that `a_hook_on_the_session_tty_asks_and_a_viewer_answers` runs inside a
/// session (PTYD_FAKE_HOOK holds the socket path). Like Claude Code's hooks it has no controlling terminal; its parent
/// shell is on the session's pty.
#[test]
fn fake_hook() {
    let Ok(path) = std::env::var("PTYD_FAKE_HOOK") else {
        return;
    };
    let id: u64 = std::env::var("ANDROMEDA_TERM_SESSION").unwrap().parse().unwrap();
    rustix::process::setsid().unwrap();
    let mut c = TestClient::connect(Path::new(&path));
    assert!(barrier(&mut c).is_empty());
    let post = |c: &mut TestClient, post| c.send(ClientMsg::AgentPost { id, post });
    post(&mut c, ChatPost::ToolStart { key: "t1".into(), tool: "Bash".into(), object: "rm x".into() });
    assert_eq!(c.recv().0, HolderMsg::Posted);
    let choices = vec!["Yes".into(), "No".into()];
    post(&mut c, ChatPost::Ask { tool: "Bash".into(), object: "rm x".into(), detail: "rm x".into(), choices });
    assert_eq!(c.recv().0, HolderMsg::Posted);
    match c.recv().0 {
        HolderMsg::AskAnswer { choice } => println!("ANSWER {choice}"),
        other => println!("UNEXPECTED {other:?}"),
    }
}

/// A hook on the session's tty posts an ask; a viewer answers it and the hook gets the choice. A client on another
/// tty is refused: its ask ends at once and no viewer sees it.
#[test]
fn a_hook_on_the_session_tty_asks_and_a_viewer_answers() {
    let (_d, path) = start(Config::default());
    let exe = std::env::current_exe().unwrap();
    let mut window = TestClient::connect(&path);
    window.send(ClientMsg::Spawn {
        req: 7,
        size: WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 },
        cwd: String::new(),
        // The trailing command keeps sh as the hook's parent (no exec of the last command).
        argv: vec![
            "sh".into(),
            "-c".into(),
            "\"$0\" fake_hook --exact --nocapture --test-threads=1; sleep 30".into(),
            exe.to_string_lossy().into_owned(),
        ],
        env: vec!["PATH=/usr/bin:/bin".into(), format!("PTYD_FAKE_HOOK={}", path.display())],
    });
    let (HolderMsg::Spawned { id, .. }, Some(_fd)) = window.recv() else { panic!("no session") };

    let mut stranger = connect_v3(&path);
    let choices = vec!["Yes".into()];
    let ask = ChatPost::Ask { tool: "Bash".into(), object: "stranger".into(), detail: String::new(), choices };
    stranger.send(ClientMsg::AgentPost { id, post: ask });
    assert_eq!(stranger.recv().0, HolderMsg::Posted);
    assert_eq!(stranger.recv().0, HolderMsg::AskDone, "an ask from another tty must end at once");

    let mut viewer = FrameViewer::join(&path, id);
    let mut items = std::collections::BTreeMap::new();
    let deadline = Instant::now() + TIMEOUT;
    let mut answered = false;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        match viewer.c.try_recv(left).map(|m| m.0) {
            Some(HolderMsg::Frame { id: i, frame }) if i == id => {
                viewer.unacked = None;
                viewer.on_frame(id, frame, true, "chat");
            }
            Some(HolderMsg::Chat { id: i, items: changed }) if i == id => {
                for item in changed {
                    items.insert(item.n, item.body);
                }
            }
            Some(_) => {}
            None => panic!("the viewer never saw the answered ask; items {items:?}"),
        }
        let ask = items.iter().find(|(_, b)| matches!(b, ChatBody::Ask { .. }));
        match ask {
            Some((&n, ChatBody::Ask { state: AskState::Open, .. })) if !answered => {
                viewer.c.send(ClientMsg::AnswerAsk { id, n, choice: 1 });
                answered = true;
            }
            Some((_, ChatBody::Ask { state: AskState::Answered(1), .. })) => break,
            _ => {}
        }
    }
    assert!(
        !items.values().any(|b| matches!(b, ChatBody::Ask { object, .. } if object == "stranger")),
        "a viewer saw the refused ask"
    );
    window.read_until(id, 0, Vec::new(), |s| contains(s, "ANSWER 1"));
}

/// A phone tab has no window to answer terminal queries (fish waits 10 s for its DA1 reply): the holder answers.
#[test]
fn a_session_no_window_holds_gets_query_replies() {
    let (_d, path) = start(Config::default());
    let script = r#"stty -icanon -echo; printf '\033[c'; r=$(timeout --foreground 3 head -c 6 | tr '\033' E); echo "got:$r."; sleep 5"#;
    let (id, mut viewer) = spawn_view(&path, &["sh", "-c", script]);
    viewer.until_shows(id, "got:E[?62;.", "viewer");
}

/// The window that gets output live answers its queries itself, so the holder does not answer twice.
#[test]
fn a_held_session_gets_no_query_replies_from_the_holder() {
    let (_d, path) = start(Config::default());
    let (id, mut viewer) = spawn_view(&path, &["sh"]);
    let mut window = TestClient::connect(&path);
    window.send(ClientMsg::Attach { id });
    let (HolderMsg::Attached { .. }, Some(_fd)) = window.recv() else { panic!("the window did not attach") };
    let line = r#"stty -icanon -echo; printf '\033[c'; n=$(timeout --foreground 1 head -c 1 | wc -c); echo "n=$n.""#;
    viewer.c.send(ClientMsg::Input { id, bytes: format!("{line}\r").into_bytes() });
    viewer.until_shows(id, "n=0.", "viewer");
}
