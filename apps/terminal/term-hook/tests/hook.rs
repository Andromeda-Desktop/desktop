//! The hook as Claude runs it: inside a ptyd session, with an event on stdin; a viewer sees the chat and answers.
use andromeda_ptyd::holder::{Config, Holder};
use andromeda_ptyd::proto::{AskState, ChatBody, ClientMsg, HolderMsg, VERSION, WinSize, split_frame};
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const TIMEOUT: Duration = Duration::from_secs(10);

struct Viewer {
    stream: UnixStream,
    buf: Vec<u8>,
}

impl Viewer {
    fn send(&mut self, msg: ClientMsg) {
        self.stream.write_all(&msg.encode()).unwrap();
    }

    fn recv(&mut self, deadline: Instant) -> HolderMsg {
        loop {
            if let Some((tag, payload, used)) = split_frame(&self.buf).unwrap() {
                let msg = HolderMsg::decode_for(tag, payload, VERSION).unwrap();
                self.buf.drain(..used);
                return msg;
            }
            let left = deadline.saturating_duration_since(Instant::now()).max(Duration::from_millis(1));
            self.stream.set_read_timeout(Some(left)).unwrap();
            let mut chunk = [0u8; 65536];
            let n = self.stream.read(&mut chunk).expect("no message before the deadline");
            assert!(n > 0, "the holder hung up");
            self.buf.extend_from_slice(&chunk[..n]);
        }
    }
}

struct Setup {
    dir: tempfile::TempDir,
    viewer: Viewer,
    id: u64,
    items: BTreeMap<u64, ChatBody>,
}

/// Starts a holder at `$ANDROMEDA_PTYD_SOCKET` and spawns `script` as a viewer; `$H` is the hook,
/// `$F` the fixtures folder, and the current folder the temporary folder.
fn setup(script: &str) -> Setup {
    let dir = tempfile::tempdir().unwrap();
    std::fs::create_dir(dir.path().join("andromeda")).unwrap();
    let listener = UnixListener::bind(dir.path().join("andromeda/ptyd-1.sock")).unwrap();
    let config = Config { idle_exit: None, ..Config::default() };
    std::thread::spawn(move || Holder::new(listener, config).unwrap().run().unwrap());
    let stream = UnixStream::connect(dir.path().join("andromeda/ptyd-1.sock")).unwrap();
    let mut viewer = Viewer { stream, buf: Vec::new() };
    let deadline = Instant::now() + TIMEOUT;
    viewer.send(ClientMsg::Hello { version: VERSION });
    while !matches!(viewer.recv(deadline), HolderMsg::Version { .. }) {}
    let fixtures = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures");
    viewer.send(ClientMsg::SpawnView {
        req: 1,
        size: WinSize { cols: 80, rows: 24, xpixel: 0, ypixel: 0 },
        cwd: dir.path().to_string_lossy().into_owned(),
        // The trailing sleep keeps sh, which has the session's tty, as the hook's parent.
        argv: vec!["sh".into(), "-c".into(), format!("{script}; sleep 30")],
        env: vec![
            "PATH=/usr/bin:/bin".into(),
            format!("ANDROMEDA_PTYD_SOCKET={}", dir.path().join("andromeda/ptyd-1.sock").display()),
            format!("H={}", env!("CARGO_BIN_EXE_andromeda-term-hook")),
            format!("F={fixtures}"),
        ],
        workspace: 0,
    });
    let id = loop {
        match viewer.recv(deadline) {
            HolderMsg::SpawnedView { id, .. } => break id,
            HolderMsg::SpawnFailed { .. } => panic!("spawn failed"),
            _ => {}
        }
    };
    Setup { dir, viewer, id, items: BTreeMap::new() }
}

impl Setup {
    /// Reads until `done` holds for the chat items; acks frames so chat rounds go on.
    fn until(&mut self, what: &str, done: impl Fn(&BTreeMap<u64, ChatBody>) -> bool) {
        let deadline = Instant::now() + TIMEOUT;
        while !done(&self.items) {
            assert!(Instant::now() < deadline, "{what}: not seen; items {:?}", self.items);
            match self.viewer.recv(deadline) {
                HolderMsg::Frame { id, frame } if id == self.id => {
                    self.viewer.send(ClientMsg::FrameAck { id, seq: frame.seq });
                }
                HolderMsg::Chat { id, items } if id == self.id => {
                    self.items.extend(items.into_iter().map(|i| (i.n, i.body)));
                }
                _ => {}
            }
        }
    }

    fn open_ask(&self) -> Option<u64> {
        self.items.iter().find_map(|(n, b)| matches!(b, ChatBody::Ask { state: AskState::Open, .. }).then_some(*n))
    }

    /// Waits for the script to write `done` and returns the hook's exit code and stdout.
    fn result(&self) -> (String, String) {
        let path = |name: &str| -> PathBuf { self.dir.path().join(name) };
        let deadline = Instant::now() + TIMEOUT;
        while !path("done").exists() {
            assert!(Instant::now() < deadline, "the hook did not exit");
            std::thread::sleep(Duration::from_millis(10));
        }
        let read = |p: &Path| std::fs::read_to_string(p).unwrap().trim().to_string();
        (read(&path("rc")), read(&path("out")))
    }
}

fn suggestion(n: usize) -> serde_json::Value {
    let text = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures/permission_request.json"));
    serde_json::from_str::<serde_json::Value>(&text.unwrap()).unwrap()["permission_suggestions"][n].clone()
}

const ASK: &str = r#""$H" < "$F/permission_request.json" > out; echo $? > rc; touch done"#;

/// A viewer picks the first suggestion on the ask: Claude gets allow with that permission update.
#[test]
fn a_viewer_answer_reaches_claude_as_the_decision() {
    let mut s = setup(&format!(r#""$H" < "$F/pre_tool_use.json"; {ASK}"#));
    s.until("open ask", |items| {
        let tool = items.values().any(|b| matches!(b, ChatBody::Tool { object, .. } if object == "touch probe-file"));
        tool && items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Open, .. }))
    });
    let n = s.open_ask().unwrap();
    s.viewer.send(ClientMsg::AnswerAsk { id: s.id, n, choice: 1 });
    let (rc, out) = s.result();
    assert_eq!(rc, "0");
    let out: serde_json::Value = serde_json::from_str(&out).unwrap();
    let decision = &out["hookSpecificOutput"]["decision"];
    assert_eq!(out["hookSpecificOutput"]["hookEventName"], "PermissionRequest");
    assert_eq!(decision["behavior"], "allow");
    assert_eq!(decision["updatedPermissions"], serde_json::json!([suggestion(0)]));
}

/// The tool ends while the hook waits (the user answered in the terminal): the hook exits 0 and prints nothing, so
/// Claude keeps the terminal's answer.
#[test]
fn an_ask_answered_in_the_terminal_ends_the_hook_silently() {
    let mut s = setup(&format!(
        r#""$H" < "$F/pre_tool_use.json"; ({ASK}) & while [ ! -e go ]; do sleep 0.01; done; "$H" < "$F/post_tool_use.json""#
    ));
    s.until("open ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Open, .. })));
    std::fs::write(s.dir.path().join("go"), "").unwrap();
    s.until("settled ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Elsewhere, .. })));
    assert_eq!(s.result(), ("0".into(), String::new()));
}

/// A codex Stop posts its text, then the turn end, in that order.
#[test]
fn a_codex_stop_posts_its_text_before_the_turn_end() {
    let stop = r#"{"hook_event_name":"Stop","turn_id":"t1","last_assistant_message":"OMEGA"}"#;
    let mut s = setup(&format!(r#"printf '%s' '{stop}' | "$H" --agent codex > out; echo $? > rc; touch done"#));
    s.until("turn end", |items| items.values().any(|b| matches!(b, ChatBody::TurnEnd)));
    let bodies: Vec<_> = s.items.values().cloned().collect();
    assert_eq!(bodies, vec![ChatBody::Text { text: "OMEGA".into(), done: true }, ChatBody::TurnEnd]);
    assert_eq!(s.result(), ("0".into(), String::new()));
}

const OC_TOOL: &str = r#"{"event":"tool_start","key":"call-1","tool":"bash","object":"touch x"}"#;
const OC_ASK: &str = r#"{"event":"ask","id":"per_1","tool":"bash","object":"touch x","detail":"","always":["touch *"]}"#;

/// The opencode child streams events; a viewer's Always on its ask comes back as one reply line.
#[test]
fn an_opencode_ask_answer_comes_back_as_a_reply_line() {
    let script = format!(
        r#"{{ printf '%s\n' '{OC_TOOL}' '{OC_ASK}'; while [ ! -e go ]; do sleep 0.01; done; }} | "$H" --agent opencode > out; echo $? > rc; touch done"#
    );
    let mut s = setup(&script);
    s.until("open ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Open, .. })));
    let n = s.open_ask().unwrap();
    s.viewer.send(ClientMsg::AnswerAsk { id: s.id, n, choice: 1 });
    s.until("answered ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Answered(1), .. })));
    let out = s.dir.path().join("out");
    let deadline = Instant::now() + TIMEOUT;
    while std::fs::read_to_string(&out).unwrap_or_default().is_empty() {
        assert!(Instant::now() < deadline, "no reply line");
        std::thread::sleep(Duration::from_millis(10));
    }
    std::fs::write(s.dir.path().join("go"), "").unwrap();
    assert_eq!(s.result(), ("0".into(), r#"{"ask":"per_1","reply":"always"}"#.into()));
}

/// An ask answered in the opencode TUI (ask_end) ends the card as answered elsewhere, with no reply line.
#[test]
fn an_opencode_ask_answered_in_the_tui_ends_elsewhere() {
    let end = r#"{"event":"ask_end","id":"per_1"}"#;
    let script = format!(
        r#"{{ printf '%s\n' '{OC_TOOL}' '{OC_ASK}'; while [ ! -e go ]; do sleep 0.01; done; printf '%s\n' '{end}'; while [ ! -e go2 ]; do sleep 0.01; done; }} | "$H" --agent opencode > out; echo $? > rc; touch done"#
    );
    let mut s = setup(&script);
    s.until("open ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Open, .. })));
    std::fs::write(s.dir.path().join("go"), "").unwrap();
    s.until("settled ask", |items| items.values().any(|b| matches!(b, ChatBody::Ask { state: AskState::Elsewhere, .. })));
    std::fs::write(s.dir.path().join("go2"), "").unwrap();
    assert_eq!(s.result(), ("0".into(), String::new()));
}

// install, status and uninstall through the binary, in a temporary home: the user's own entries survive byte for byte
// through a symlink, and a file that is not ours is never touched.
#[test]
fn install_and_uninstall_keep_the_users_config() {
    let home = tempfile::tempdir().unwrap();
    let run = |args: &[&str]| {
        let out = std::process::Command::new(env!("CARGO_BIN_EXE_andromeda-term-hook"))
            .args(args)
            .env_clear()
            .env("HOME", home.path())
            .output()
            .unwrap();
        let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
        (out.status.code(), stdout.lines().next().unwrap_or_default().to_string())
    };
    let real = home.path().join("dotfiles/codex-hooks.json");
    std::fs::create_dir_all(real.parent().unwrap()).unwrap();
    let user = "{\n\t\"x\": 1.50,\n\t\"hooks\": {\n\t\t\"Stop\": [\n\t\t\t{\n\t\t\t\t\"hooks\": [\n\t\t\t\t\t{\n\t\t\t\t\t\t\"type\": \"command\",\n\t\t\t\t\t\t\"command\": \"notify.sh\",\n\t\t\t\t\t\t\"timeout\": 1e+3\n\t\t\t\t\t}\n\t\t\t\t]\n\t\t\t}\n\t\t]\n\t}\n}\n";
    std::fs::write(&real, user).unwrap();
    let codex = home.path().join(".codex/hooks.json");
    std::fs::create_dir_all(codex.parent().unwrap()).unwrap();
    std::os::unix::fs::symlink(&real, &codex).unwrap();
    let agy = home.path().join(".gemini/config/hooks.json");
    std::fs::create_dir_all(agy.parent().unwrap()).unwrap();
    std::os::unix::fs::symlink("../../dotfiles/agy-hooks.json", &agy).unwrap();
    let status = std::process::Command::new(env!("CARGO_BIN_EXE_andromeda-term-hook"))
        .args(["status", "codex"])
        .env_clear()
        .env("HOME", home.path())
        .output()
        .unwrap();
    assert_eq!(String::from_utf8_lossy(&status.stdout), format!("missing\n{}\n", real.display()));
    let killed = home.path().join("dotfiles/.codex-hooks.json.andromeda-1");
    std::fs::write(&killed, "half").unwrap();
    for agent in ["codex", "agy", "opencode"] {
        assert_eq!(run(&["status", agent]), (Some(0), "missing".into()), "{agent}");
        assert_eq!(run(&["install", agent]).0, Some(0), "{agent}");
        assert_eq!(run(&["status", agent]), (Some(0), "installed".into()), "{agent}");
        assert_eq!(run(&["uninstall", agent]).0, Some(0), "{agent}");
        assert_eq!(run(&["status", agent]), (Some(0), "missing".into()), "{agent}");
    }
    assert!(!killed.exists());
    assert!(std::fs::symlink_metadata(&codex).unwrap().file_type().is_symlink());
    assert!(std::fs::symlink_metadata(&agy).unwrap().file_type().is_symlink());
    assert!(home.path().join("dotfiles/agy-hooks.json").exists());
    assert_eq!(std::fs::read_to_string(&real).unwrap(), user);
    let plugin = home.path().join(".config/opencode/plugins/andromeda-terminal.js");
    assert!(!plugin.exists());

    std::fs::write(&plugin, "// someone else's plugin\n").unwrap();
    assert_eq!(run(&["status", "opencode"]), (Some(0), "foreign".into()));
    assert_eq!(run(&["install", "opencode"]).0, Some(3));
    assert_eq!(run(&["uninstall", "opencode"]).0, Some(3));
    assert_eq!(std::fs::read_to_string(&plugin).unwrap(), "// someone else's plugin\n");
    std::fs::write(&real, "not json").unwrap();
    assert_eq!(run(&["status", "codex"]), (Some(0), "foreign".into()));
    assert_eq!(run(&["install", "codex"]).0, Some(3));
    assert_eq!(std::fs::read_to_string(&real).unwrap(), "not json");

    use std::os::unix::fs::PermissionsExt;
    std::fs::write(&real, "{}\n").unwrap();
    let dotfiles = real.parent().unwrap();
    std::fs::set_permissions(dotfiles, std::fs::Permissions::from_mode(0o555)).unwrap();
    let readonly = run(&["install", "codex"]).0;
    std::fs::set_permissions(dotfiles, std::fs::Permissions::from_mode(0o755)).unwrap();
    assert_eq!(readonly, Some(5));
}
