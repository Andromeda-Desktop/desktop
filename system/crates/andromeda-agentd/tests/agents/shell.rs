use std::fs;
use std::io::{BufReader, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::PathBuf;
use std::time::{Duration, Instant};

use serde_json::{Value, json};
use tokio::io::AsyncReadExt;
use tokio::net::UnixListener;

use super::{Desktop, Lines, accept, access, act, allow, answer, end, hidden, ok, ready, state, within};

async fn wake(socket: &UnixListener) {
    let mut command = String::new();
    within("shell command", accept(socket).await.reader.read_to_string(&mut command)).await.unwrap();
    assert_eq!(command, "agents-watch");
}

#[tokio::test]
async fn registration_question_and_restart_wake_the_shell() {
    let desktop = Desktop::start();
    let _provider = desktop.compositor().await;
    let socket = desktop.bind("andromeda-shell-wayland-0.sock");
    let _owner = desktop.agent().await;
    wake(&socket).await;
    let mut client = desktop.client().await;
    client.send(&access()).await;
    wake(&socket).await;
    let mut shell = desktop.client().await;
    shell.send(&json!({"op":"watch_agents"})).await;
    state(&mut shell, "asking").await;
    assert!(ok(&answer(&mut shell, "allow", "all").await));
    assert!(ok(&client.recv().await));
    state(&mut shell, "running").await;
    drop(shell);
    wake(&socket).await;
    wake(&socket).await;
    let mut again = desktop.client().await;
    again.send(&json!({"op":"watch_agents"})).await;
    state(&mut again, "running").await;
}

#[tokio::test]
async fn registration_order_is_numeric() {
    let desktop = Desktop::start();
    let mut shell = desktop.watch().await;
    let mut owners = Vec::new();
    for i in 1..=12 {
        let mut client = desktop.client().await;
        let reply = client.request(&json!({"op":"agent","name":"A"})).await;
        assert_eq!(reply["value"]["agent"], format!("g{i}"));
        owners.push(client);
    }
    loop {
        let list = shell.recv().await;
        let agents = list["agents"].as_array().unwrap();
        if agents.len() == 12 {
            for (i, agent) in agents.iter().enumerate() {
                assert_eq!(agent["id"], format!("g{}", i + 1));
            }
            break;
        }
    }
}

#[tokio::test]
async fn picker_tracks_windows_only_during_questions() {
    let desktop = Desktop::start();
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    assert!(shell.recv().await.get("windows").is_none());
    client.send(&access()).await;
    let list = shell.recv().await;
    assert_eq!(list["windows"][0], json!({"id":"w1","app_id":"one","title":""}));
    let windows = json!([{"id":"w3","app_id":"three","title":"Notes"},{"id":"w2","app_id":"two","title":"Draft"}]);
    let mut full = windows.clone();
    full[0]["focused"] = true.into();
    provider.send(&json!({"op":"event","seq":1,"delta":{"windows":full}})).await;
    assert_eq!(shell.recv().await["windows"], windows);
    assert!(ok(&answer(&mut shell, "allow", "all").await));
    assert!(ok(&client.recv().await));
    assert!(shell.recv().await.get("windows").is_none());
    provider.send(&json!({"op":"event","seq":2,"delta":{"windows":[]}})).await;
    within("windows gone", async {
        while client.request(&json!({"op":"state","agent":"g1"})).await["value"]["windows"] != json!([]) {}
    })
    .await;
    assert!(ok(&shell.request(&json!({"op":"answer","agent":"g1","event":"pause"})).await));
}

#[tokio::test]
async fn remembered_program_survives_restart_and_stop_forgets_it() {
    let home = tempfile::tempdir().unwrap();
    let path = home.path().join("andromeda/agents/rules.json");
    let programs = json!({"op":"rules"});
    for first in [true, false] {
        let desktop = Desktop::with_state(Some(home.path()));
        let _provider = desktop.compositor().await;
        let host = desktop.bind("andromeda-wayland-0.sock");
        let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
        let mut shell = desktop.watch().await;
        let owner = desktop.agent().await;
        state(&mut shell, "none").await;
        let mut client = desktop.client().await;
        client.send(&access()).await;
        if first {
            state(&mut shell, "asking").await;
            let reply = shell
                .request(&json!({"op":"answer","event":"allow","scope":"separate","agent":"g1","remember":true}))
                .await;
            assert!(ok(&reply), "{reply}");
            assert_eq!(fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
            let known = &desktop.client().await.request(&programs).await["value"]["programs"];
            assert_eq!(known.as_array().unwrap().len(), 1);
            assert!(PathBuf::from(known[0]["program"].as_str().unwrap()).is_absolute());
        }
        let next = shell.recv().await;
        assert_eq!(next["agents"][0]["state"], "starting");
        let mut ipc = accept(&host).await;
        assert_eq!(ipc.recv().await["cmd"], "agent-session-start");
        let _hidden = ready(ipc, &listener, &mut shell, &mut client).await;
        if first {
            drop(owner);
        } else {
            assert!(ok(&answer(&mut shell, "stop", "").await));
            state(&mut shell, "none").await;
            client.send(&access()).await;
            state(&mut shell, "asking").await;
            assert!(ok(&answer(&mut shell, "refuse", "").await));
        }
        end(&host).await;
    }
    let desktop = Desktop::with_state(Some(home.path()));
    assert_eq!(desktop.client().await.request(&programs).await["value"]["programs"], json!([]));
}

#[tokio::test]
async fn the_users_rules_pause_agents_on_lock_and_turn_them_off() {
    let home = tempfile::tempdir().unwrap();
    let desktop = Desktop::with_state(Some(home.path()));
    let mut user = desktop.compositor().await;
    let host = desktop.bind("andromeda-wayland-0.sock");
    let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
    let mut shell = desktop.watch().await;
    let mut settings = desktop.client().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let _hidden = hidden(&host, &listener, &mut shell, &mut client).await;

    user.send(&json!({"op":"locked","locked":true})).await;
    user.send(&json!({"op":"locked","locked":false})).await;
    user.send(&json!({"op":"event","seq":1,"delta":{"windows":[]}})).await;
    within("the lock", async {
        while settings.request(&json!({"op":"state"})).await["value"]["windows"] != json!([]) {}
    })
    .await;
    let reply = settings.request(&json!({"op":"set_rules","stop_when_locked":true})).await;
    assert_eq!(reply["value"], json!({"may_ask":true,"stop_when_locked":true,"programs":[]}));
    assert_eq!(shell.recv().await["agents"][0]["state"], "running", "a lock without the rule stopped the agent");
    user.send(&json!({"op":"locked","locked":true})).await;
    state(&mut shell, "paused").await;
    user.send(&json!({"op":"locked","locked":false})).await;
    assert!(ok(&answer(&mut shell, "resume", "").await));
    assert_eq!(accept(&host).await.recv().await["cmd"], "agent-session-resume");
    assert_eq!(client.request(&json!({"op":"state","agent":"g1"})).await["ok"], true);

    assert!(ok(&settings.request(&json!({"op":"set_rules","may_ask":false})).await));
    state(&mut shell, "none").await;
    end(&host).await;
    assert_eq!(client.request(&access()).await["error"]["code"], "permission_denied");
    assert!(!ok(&settings.request(&json!({"op":"set_rules","may_ask":"yes"})).await));

    let again = Desktop::with_state(Some(home.path()));
    let kept = again.client().await.request(&json!({"op":"rules"})).await;
    assert_eq!(kept["value"], json!({"may_ask":false,"stop_when_locked":true,"programs":[]}));

    assert!(ok(&settings.request(&json!({"op":"set_rules","may_ask":true})).await));
    client.send(&access()).await;
    state(&mut shell, "asking").await;
}

async fn reply(provider: &mut Lines, call: &Value, value: Value) {
    let mut result = json!({"op":"result","id":call["id"],"ok":true});
    result["value"] = value;
    provider.send(&result).await;
}

fn pictures() -> Value {
    json!({"op":"pictures","agent":"g1","max_pixels":2048})
}

async fn picture(desktop: &Desktop, provider: &mut Lines, shell: &mut Lines, id: &str, rev: u32) -> PathBuf {
    let changes = json!({"rev":rev,"width":64,"height":64,"quiet_ms":50,"whole":true,
        "areas":[{"x":0,"y":0,"width":64,"height":64}],"popups":[{"x":-64,"y":0,"width":64,"height":64,"changed":true}]});
    let call = provider.recv().await;
    assert_eq!(call["action"], "window.changes");
    assert_eq!(call["args"]["id"], id);
    if rev > 1 {
        assert_eq!(call["args"]["since"], rev - 1);
        assert!(call["args"]["wait_ms"].as_u64().unwrap() > 0);
    }
    reply(provider, &call, changes.clone()).await;
    let call = provider.recv().await;
    assert_eq!(call["action"], "window.capture");
    assert_eq!(call["args"], json!({"id":id}));
    let mut raw = tempfile::NamedTempFile::new_in(desktop.dir.path()).unwrap();
    raw.write_all(&vec![255; 128 * 64 * 4]).unwrap();
    reply(
        provider,
        &call,
        json!({"changes":changes,"path":raw.path(),"pid":0,"title":"","width":128,
        "height":64,"x":-64,"y":0,"scale":1.0,"stride":512}),
    )
    .await;
    let line = shell.recv().await;
    let path = PathBuf::from(line["picture"].as_str().unwrap());
    assert_eq!(path.parent(), Some(desktop.dir.path()));
    assert!(path.file_name().unwrap().to_str().unwrap().starts_with("andromeda-agent-view-"));
    assert_eq!(fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
    let png = png::Decoder::new(BufReader::new(fs::File::open(&path).unwrap())).read_info().unwrap();
    assert_eq!((png.info().width, png.info().height), (64, 32));
    path
}

#[tokio::test]
async fn paused_pictures_follow_last_use_and_keep_only_one_file() {
    let desktop = Desktop::start();
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    allow(&mut shell, &mut client, "windows").await;
    client.send(&act("window.focus", json!({"id":"w2"}))).await;
    let call = provider.recv().await;
    reply(&mut provider, &call, Value::Null).await;
    assert!(ok(&client.recv().await));
    assert_eq!(state(&mut shell, "running").await["app"], "two");
    let invalid = client.request(&act("window.focus", json!({"id":"w1","extra":1}))).await;
    assert_eq!(invalid["error"]["code"], "invalid_argument");
    assert!(ok(&answer(&mut shell, "pause", "").await));
    assert_eq!(state(&mut shell, "paused").await["app"], "two");
    assert!(ok(&shell.request(&pictures()).await));
    let first = picture(&desktop, &mut provider, &mut shell, "w2", 1).await;
    let start = Instant::now();
    let second = picture(&desktop, &mut provider, &mut shell, "w2", 2).await;
    assert!(start.elapsed() >= Duration::from_millis(950));
    assert!(!first.exists());
    let wait = provider.recv().await;
    assert_eq!(wait["args"]["since"], 2);
    reply(
        &mut provider,
        &wait,
        json!({"rev":2,"width":64,"height":64,"quiet_ms":8000,
        "whole":false,"areas":[],"popups":[]}),
    )
    .await;
    let again = provider.recv().await;
    assert_eq!(again["action"], "window.changes");
    assert_eq!(again["args"], wait["args"]);
    assert!(ok(&shell.request(&pictures()).await));
    assert!(!second.exists());
    let replacement = picture(&desktop, &mut provider, &mut shell, "w2", 1).await;
    assert!(ok(&shell.request(&json!({"op":"pictures","agent":null})).await));
    assert!(!replacement.exists());
}

#[tokio::test]
async fn separate_pictures_use_its_focus_and_end_with_the_watcher() {
    let desktop = Desktop::start();
    let _provider = desktop.compositor().await;
    let host = desktop.bind("andromeda-wayland-0.sock");
    let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let mut provider = hidden(&host, &listener, &mut shell, &mut client).await;
    assert!(ok(&shell.request(&pictures()).await));
    let path = picture(&desktop, &mut provider, &mut shell, "w9", 1).await;
    drop(shell);
    within("picture removed", async {
        while path.exists() {
            tokio::task::yield_now().await;
        }
    })
    .await;
}

#[tokio::test]
async fn an_agent_waits_while_the_user_has_its_desktop() {
    let desktop = Desktop::start();
    let _provider = desktop.compositor().await;
    let host = desktop.bind("andromeda-wayland-0.sock");
    let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let _hidden = hidden(&host, &listener, &mut shell, &mut client).await;
    let read = json!({"op":"state","agent":"g1"});
    assert!(ok(&client.request(&read).await));

    assert!(ok(&answer(&mut shell, "take_over", "").await));
    let taken = state(&mut shell, "taken").await;
    assert_eq!((&taken["scope"], &taken["display"]), (&json!("separate"), &json!("wayland-agent-7")));
    assert!(!ok(&client.request(&read).await));
    assert!(!ok(&answer(&mut shell, "take_over", "").await));
    assert!(ok(&answer(&mut shell, "resume", "").await));
    state(&mut shell, "running").await;
    assert!(ok(&client.request(&read).await));

    // A shell that ends while the user is in control gives nothing back.
    assert!(ok(&answer(&mut shell, "take_over", "").await));
    drop(shell);
    let mut shell = desktop.client().await;
    shell.send(&json!({"op":"watch_agents"})).await;
    state(&mut shell, "paused").await;
}
