mod history;
mod marks;
mod shell;
use std::os::fd::OwnedFd;
use std::path::PathBuf;
use std::process::Stdio;
use std::time::{Duration, Instant};

use serde_json::{Value, json};
use tokio::io::{AsyncBufReadExt, AsyncReadExt};
use tokio::net::{UnixListener, UnixStream};
use tokio::process::{Child, Command};

use super::{Env, Lines, accept, action, hello, ok, within};

struct Desktop {
    child: Child,
    dir: tempfile::TempDir,
}

impl Desktop {
    fn start() -> Self {
        Self::with_state(None)
    }

    fn with_state(state: Option<&std::path::Path>) -> Self {
        let dir = tempfile::tempdir().unwrap();
        let listener = std::os::unix::net::UnixListener::bind(dir.path().join("agentd.sock")).unwrap();
        let child = Command::new(env!("CARGO_BIN_EXE_andromeda-agent-broker"))
            .env("XDG_RUNTIME_DIR", dir.path())
            .env("XDG_STATE_HOME", state.unwrap_or(dir.path()))
            .env("ANDROMEDA_AGENT_SHELL", std::env::current_exe().unwrap())
            .stdin(Stdio::from(OwnedFd::from(listener)))
            .kill_on_drop(true)
            .spawn()
            .unwrap();
        Self { child, dir }
    }

    fn socket(&self) -> PathBuf {
        self.dir.path().join("agentd.sock")
    }

    async fn client(&self) -> Lines {
        Lines::new(UnixStream::connect(self.socket()).await.unwrap())
    }

    async fn watch(&self) -> Lines {
        let mut shell = self.client().await;
        assert_eq!(shell.request(&json!({"op":"watch_agents"})).await, json!({"agents":[]}));
        shell
    }

    async fn agent(&self) -> Lines {
        let mut owner = self.client().await;
        let registered = owner.request(&json!({"op":"agent","name":format!("A\n{}","λ".repeat(80))})).await;
        assert_eq!(registered["value"]["agent"], "g1");
        owner
    }

    fn bind(&self, name: &str) -> UnixListener {
        UnixListener::bind(self.dir.path().join(name)).unwrap()
    }

    async fn compositor(&self) -> Lines {
        let mut provider = accept(&self.bind("andromeda-provider-wayland-0.sock")).await;
        let mut manifest = hello("host");
        manifest["provider"] = "compositor".into();
        let actions = manifest["actions"].as_array_mut().unwrap();
        let args = json!([{"name":"id","type":"id","required":true}]);
        for name in ["window.focus", "window.changes", "window.capture"] {
            let mut entry = action(name, &args);
            entry["internal"] = json!(name == "window.capture");
            actions.push(entry);
        }
        provider.send(&manifest).await;
        provider.send(&json!({"op":"snapshot","seq":0,"state":{"windows":windows(),"private":"hidden"}})).await;
        let mut client = self.client().await;
        within("provider snapshot", async {
            while client.request(&json!({"op":"state"})).await["value"]["windows"] != windows() {}
        })
        .await;
        provider
    }
}

fn windows() -> Value {
    json!([{"id":"w1","app_id":"one"},{"id":"w2","app_id":"two"},{"id":"w3","app_id":"secret"}])
}

fn access() -> Value {
    json!({"op":"access","agent":"g1","reason":"write a note"})
}

fn act(action: &str, args: Value) -> Value {
    let mut request = json!({"op":"act","agent":"g1","action":action});
    request["args"] = args;
    request
}

async fn state(shell: &mut Lines, expected: &str) -> Value {
    within(expected, async {
        loop {
            let snapshot = shell.recv().await;
            assert!(snapshot["agents"].is_array(), "{snapshot}");
            let agent = &snapshot["agents"][0];
            if agent["state"] == expected {
                return agent.clone();
            }
        }
    })
    .await
}

async fn answer(shell: &mut Lines, event: &str, scope: &str) -> Value {
    shell.send(&json!({"op":"answer","agent":"g1","event":event,"scope":scope,"windows":["w1","w2"]})).await;
    loop {
        let reply = shell.recv().await;
        if reply.get("ok").is_some() {
            return reply;
        }
    }
}

async fn allow(shell: &mut Lines, client: &mut Lines, scope: &str) {
    client.send(&access()).await;
    state(shell, "asking").await;
    assert!(ok(&answer(shell, "allow", scope).await));
    assert_eq!(client.recv().await["value"], json!({"scope":scope}));
    assert_eq!(state(shell, "running").await["scope"], scope);
}

#[tokio::test]
async fn questions_follow_their_connections_and_refusal_holds() {
    let desktop = Desktop::start();
    let mut owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let start = Instant::now();
    client.send(&access()).await;
    let mut line = String::new();
    tokio::time::timeout(Duration::from_secs(7), client.reader.read_line(&mut line)).await.unwrap().unwrap();
    assert!(start.elapsed() >= Duration::from_secs(5));
    assert_eq!(serde_json::from_str::<Value>(&line).unwrap()["error"]["code"], "unavailable");
    let mut shell = desktop.client().await;
    let snapshot = shell.request(&json!({"op":"watch_agents"})).await;
    let agent = &snapshot["agents"][0];
    assert_eq!(agent["state"], "none");
    assert_eq!(agent["name"], format!("A{}", "λ".repeat(63)));
    assert!(agent["program"].is_string() && agent["cwd"].is_string());
    assert_eq!(answer(&mut shell, "resume", "").await["error"]["code"], "conflict");
    for op in ["act", "state", "help"] {
        assert_eq!(
            client.request(&json!({"op":op,"agent":"g1"})).await["error"]["hint"],
            "call use_desktop with a reason first"
        );
    }
    client.send(&json!({"op":"access","agent":"g1","reason":format!("\t{}","字".repeat(400))})).await;
    assert_eq!(state(&mut shell, "asking").await["reason"], "字".repeat(300));
    assert_eq!(owner.request(&act("window.list", json!({}))).await["error"]["code"], "unavailable");
    assert_eq!(answer(&mut owner, "allow", "all").await["error"]["code"], "permission_denied");
    assert!(ok(&answer(&mut shell, "dismiss", "").await));
    assert_eq!(client.recv().await["error"]["code"], "cancelled");
    state(&mut shell, "none").await;
    client.send(&access()).await;
    state(&mut shell, "asking").await;
    client.send_raw(b"{").await;
    drop(client);
    state(&mut shell, "none").await;
    let mut client = desktop.client().await;
    client.send(&access()).await;
    state(&mut shell, "asking").await;
    drop(shell);
    assert_eq!(client.recv().await["error"]["code"], "cancelled");
    let mut shell = desktop.client().await;
    assert_eq!(shell.request(&json!({"op":"watch_agents"})).await["agents"][0]["state"], "none");
    client.send(&access()).await;
    state(&mut shell, "asking").await;
    assert!(ok(&answer(&mut shell, "refuse", "").await));
    for reply in
        [client.recv().await, client.request(&access()).await, client.request(&act("window.list", json!({}))).await]
    {
        assert_eq!(reply["error"]["code"], "permission_denied");
        assert_eq!(reply["error"]["hint"], "the user said no; do not ask again");
    }
    state(&mut shell, "refused").await;
    drop(owner);
    assert_eq!(shell.recv().await, json!({"agents":[]}));
    assert_eq!(within("watcher closes", shell.reader.read(&mut [0])).await.unwrap(), 0);
}

#[tokio::test]
async fn only_the_last_watcher_dismisses_a_question() {
    let desktop = Desktop::start();
    let mut first = desktop.watch().await;
    let mut second = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    client.send(&access()).await;
    state(&mut first, "asking").await;
    state(&mut second, "asking").await;
    drop(first);
    assert!(ok(&answer(&mut second, "allow", "all").await));
    assert_eq!(client.recv().await["value"]["scope"], "all");
    state(&mut second, "running").await;
    assert!(ok(&answer(&mut second, "stop", "").await));
    client.send(&access()).await;
    state(&mut second, "asking").await;
    drop(second);
    assert_eq!(client.recv().await["error"]["code"], "cancelled");
}

#[tokio::test]
async fn only_the_shell_can_watch_or_answer() {
    let env = Env::with_shells(vec![]);
    let mut client = env.client().await;
    for op in ["watch_agents", "rules", "set_rules", "forget_program"] {
        assert_eq!(client.request(&json!({"op":op})).await["error"]["code"], "permission_denied", "{op}");
    }
    assert_eq!(answer(&mut client, "allow", "all").await["error"]["code"], "permission_denied");
}

#[tokio::test]
async fn a_different_process_cannot_use_a_running_agent() {
    if let Some(path) = std::env::var_os("TEST_AGENT_PEER") {
        let mut client = Lines::new(UnixStream::connect(path).await.unwrap());
        for op in ["access", "act", "state", "help"] {
            let reply = client.request(&json!({"op":op,"agent":"g1","reason":"read","action":"window.list"})).await;
            assert_eq!(reply["error"]["code"], "permission_denied", "{reply}");
        }
        return;
    }
    let desktop = Desktop::start();
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    allow(&mut shell, &mut client, "all").await;
    let status = Command::new(std::env::current_exe().unwrap())
        .args(["--exact", "agents::a_different_process_cannot_use_a_running_agent"])
        .env("TEST_AGENT_PEER", desktop.socket())
        .status()
        .await
        .unwrap();
    assert!(status.success());
    drop(shell);
    assert_eq!(client.request(&access()).await["value"]["scope"], "all");
}

#[tokio::test]
async fn pause_withholds_in_flight_results_and_stop_key_pauses() {
    let desktop = Desktop::start();
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    allow(&mut shell, &mut client, "all").await;
    assert_eq!(client.request(&json!({"op":"state","agent":"g1"})).await["value"]["private"], "hidden");
    let list = act("window.list", json!({}));
    for event in ["pause", "resume", "stop"] {
        client.send(&list).await;
        let call = provider.recv().await;
        assert_eq!(call["action"], "window.list");
        if event == "resume" {
            provider.send(&json!({"op":"stop_agents"})).await;
            state(&mut shell, "paused").await;
        }
        assert!(ok(&answer(&mut shell, event, "").await));
        provider.send(&json!({"op":"result","id":call["id"],"ok":true,"value":windows()})).await;
        let reply = client.recv().await;
        assert_eq!(reply["ok"], false, "{reply}");
        assert!(!reply.to_string().contains("secret"));
        if event == "pause" {
            assert_eq!(reply["error"]["code"], "unavailable");
            assert_eq!(client.request(&list).await["error"]["code"], "unavailable");
            assert!(ok(&answer(&mut shell, "resume", "").await));
        }
    }
}

#[tokio::test]
async fn picked_windows_bound_state_actions_look_hints_and_changes() {
    let desktop = Desktop::start();
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    allow(&mut shell, &mut client, "windows").await;
    let picked = json!([windows()[0], windows()[1]]);
    let root = client.request(&json!({"op":"state","agent":"g1"})).await;
    assert_eq!(root["value"], json!({"windows":picked}));
    for path in ["windows.w9", "private"] {
        let reply = client.request(&json!({"op":"state","agent":"g1","path":path})).await;
        assert_eq!(reply["error"]["code"], "not_found");
        assert!(!reply.to_string().contains("w3"));
    }
    for name in ["window.focus", "window.look"] {
        for id in ["w3", "w9"] {
            let reply = client.request(&act(name, json!({"id":id}))).await;
            assert_eq!(reply["error"]["code"], "not_found");
            assert_eq!(reply["error"]["hint"], "");
        }
    }
    for name in ["workspace.list", "window.focus"] {
        let reply = client.request(&act(name, json!({}))).await;
        assert_eq!(reply["error"]["code"], "permission_denied");
    }
    for (name, args, value) in
        [("window.list", json!({}), windows()), ("window.focus", json!({"id":"w1"}), windows()[0].clone())]
    {
        client.send(&act(name, args)).await;
        let call = provider.recv().await;
        assert_eq!(call["action"], name);
        provider
            .send(&json!({"op":"result","id":call["id"],"ok":true,"value":value,
            "changed":{"windows":windows(),"other":"secret"}}))
            .await;
        let reply = client.recv().await;
        assert_eq!(reply["changed"], json!({"windows":picked}));
        assert!(!reply.to_string().contains("secret"));
        if name == "window.list" {
            assert_eq!(reply["value"], picked);
        }
    }
    assert_eq!(state(&mut shell, "running").await["app"], "one");
    client.send(&act("window.look", json!({"id":"w2"}))).await;
    let call = provider.recv().await;
    assert_eq!(call["action"], "window.changes");
    provider
        .send(&json!({"op":"result","id":call["id"],"ok":false,"error":{"code":"not_found","hint":"closest: w3"}}))
        .await;
    let reply = client.recv().await;
    assert_eq!(reply["error"]["code"], "not_found");
    assert!(!reply.to_string().contains("w3"));
    assert_eq!(state(&mut shell, "running").await["app"], "two");
    client.send(&act("window.list", json!({}))).await;
    let call = provider.recv().await;
    provider.send(&json!({"op":"event","seq":1,"delta":{"windows":[windows()[1],windows()[2]]}})).await;
    assert_eq!(state(&mut shell, "running").await["windows"], json!(["w2"]));
    provider.send(&json!({"op":"result","id":call["id"],"ok":true,"value":windows()})).await;
    // The call that closed a window still gets its answer, without the windows of others.
    let reply = client.recv().await;
    assert!(ok(&reply));
    assert!(!reply.to_string().contains("w3"));
    let dialog = json!({"id":"w4","app_id":"two","title":"question","parent":"w2"});
    let stranger = json!({"id":"w5","app_id":"three","title":"question","parent":"w3"});
    let event = json!({"op":"event","seq":2,"delta":{"windows":[windows()[1],windows()[2],dialog,stranger]}});
    provider.send(&event).await;
    assert_eq!(state(&mut shell, "running").await["windows"], json!(["w2", "w4"]));
    provider.send(&json!({"op":"event","seq":3,"delta":{"windows":[windows()[2]]}})).await;
    state(&mut shell, "none").await;
    assert_eq!(client.request(&act("window.list", json!({}))).await["error"]["code"], "permission_denied");
}

async fn start(shell: &mut Lines, client: &mut Lines, host: &UnixListener) -> Lines {
    client.send(&access()).await;
    state(shell, "asking").await;
    assert!(ok(&answer(shell, "allow", "separate").await));
    let starting = shell.recv().await;
    assert_eq!(starting["agents"][0]["state"], "starting");
    assert!(starting.get("windows").is_none());
    let mut ipc = accept(host).await;
    assert_eq!(ipc.recv().await, json!({"cmd":"agent-session-start","arg":"1920x1080"}));
    ipc
}

async fn end(host: &UnixListener) {
    let mut ipc = accept(host).await;
    assert_eq!(ipc.recv().await, json!({"cmd":"agent-session-end","arg":"7"}));
    ipc.send(&json!({"ok":null})).await;
}

async fn hidden(host: &UnixListener, listener: &UnixListener, shell: &mut Lines, client: &mut Lines) -> Lines {
    let ipc = start(shell, client, host).await;
    ready(ipc, listener, shell, client).await
}

async fn ready(mut ipc: Lines, listener: &UnixListener, shell: &mut Lines, client: &mut Lines) -> Lines {
    ipc.send(&json!({"ok":{"display":"wayland-agent-7","id":7,"pid":21,"state":"running"}})).await;
    let mut provider = accept(listener).await;
    let mut manifest = hello("hidden");
    manifest["provider"] = "compositor".into();
    for name in ["window.changes", "window.capture"] {
        manifest["actions"]
            .as_array_mut()
            .unwrap()
            .push(action(name, &json!([{"name":"id","type":"id","required":true}])));
    }
    provider.send(&manifest).await;
    provider
        .send(&json!({"op":"snapshot","seq":0,"state":{"windows":[{"id":"w9","app_id":"hidden","focused":true}]}}))
        .await;
    assert_eq!(client.recv().await["value"]["scope"], "separate");
    assert_eq!(state(shell, "running").await["display"], "wayland-agent-7");
    provider
}

#[tokio::test]
async fn separate_routes_only_to_its_own_provider_and_ipc() {
    let desktop = Desktop::start();
    let mut user = desktop.compositor().await;
    let host = desktop.bind("andromeda-wayland-0.sock");
    let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
    let private = desktop.bind("andromeda-wayland-agent-7.sock");
    let mut shell = desktop.watch().await;
    let mut owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let mut ipc = start(&mut shell, &mut client, &host).await;
    assert_eq!(owner.request(&act("window.list", json!({}))).await["error"]["code"], "unavailable");
    ipc.send(&json!({"err":"no space"})).await;
    let reply = client.recv().await;
    assert_eq!(reply["error"]["code"], "unavailable");
    assert_eq!(reply["error"]["message"], "no space");
    state(&mut shell, "none").await;
    let mut provider = hidden(&host, &listener, &mut shell, &mut client).await;
    let help = client.request(&json!({"op":"help","agent":"g1"})).await;
    assert_eq!(help["value"]["providers"][0]["manifest_hash"], "hidden");
    assert!(help.to_string().contains("app.open"));
    let mut script = desktop.client().await;
    assert!(!script.request(&json!({"op":"help"})).await.to_string().contains("app.open"));
    assert_eq!(script.request(&json!({"op":"state"})).await["value"]["windows"], windows());
    client.send(&act("window.list", json!({}))).await;
    let call = provider.recv().await;
    assert_eq!(call["action"], "window.list");
    provider.send(&json!({"op":"result","id":call["id"],"ok":true,"value":[{"id":"w9"}]})).await;
    assert_eq!(client.recv().await["value"], json!([{"id":"w9"}]));
    assert_eq!(
        client.request(&json!({"op":"state","agent":"g1"})).await["value"],
        json!({"windows":[{"id":"w9","app_id":"hidden","focused":true}]})
    );
    assert_eq!(client.request(&act("app.open", json!({}))).await["error"]["code"], "invalid_argument");
    client.send(&act("app.open", json!({"command":"editor --new"}))).await;
    let mut spawn = accept(&private).await;
    assert_eq!(spawn.recv().await, json!({"cmd":"msg","arg":"spawn:editor --new"}));
    spawn.send(&json!({"ok":null})).await;
    assert!(ok(&client.recv().await));
    provider.send(&json!({"op":"stop_agents"})).await;
    state(&mut shell, "paused").await;
    assert!(ok(&answer(&mut shell, "stop", "").await));
    end(&host).await;
    state(&mut shell, "none").await;
    script.send(&super::switch_request()).await;
    assert_eq!(user.recv().await["action"], "workspace.switch");
}

#[tokio::test]
async fn late_start_cannot_replace_a_new_grant() {
    let desktop = Desktop::start();
    let _user = desktop.compositor().await;
    let host = desktop.bind("andromeda-wayland-0.sock");
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let mut ipc = start(&mut shell, &mut client, &host).await;
    assert!(ok(&answer(&mut shell, "stop", "").await));
    assert_eq!(client.recv().await["error"]["code"], "cancelled");
    state(&mut shell, "none").await;
    allow(&mut shell, &mut client, "all").await;
    ipc.send(&json!({"ok":{"display":"wayland-agent-7","id":7}})).await;
    end(&host).await;
    assert_eq!(client.request(&access()).await["value"]["scope"], "all");
}

#[tokio::test]
async fn separate_ends_on_provider_loss_owner_loss_or_broker_shutdown() {
    for cause in ["provider", "owner", "shutdown"] {
        let mut desktop = Desktop::start();
        let _user = desktop.compositor().await;
        let host = desktop.bind("andromeda-wayland-0.sock");
        let listener = desktop.bind("andromeda-provider-wayland-agent-7.sock");
        let mut shell = desktop.watch().await;
        let owner = desktop.agent().await;
        let mut client = desktop.client().await;
        let provider = hidden(&host, &listener, &mut shell, &mut client).await;
        match cause {
            "owner" => {
                drop(owner);
                assert_eq!(shell.recv().await, json!({"agents":[]}));
            }
            "provider" => {
                drop(provider);
                state(&mut shell, "none").await;
            }
            _ => {
                let pid = desktop.child.id().unwrap().to_string();
                assert!(Command::new("kill").args(["-TERM", &pid]).status().await.unwrap().success());
            }
        }
        end(&host).await;
        if cause == "shutdown" {
            assert!(within("broker shutdown", desktop.child.wait()).await.unwrap().success());
        }
    }
}

#[tokio::test]
async fn mcp_asks_before_using_the_desktop() {
    let desktop = Desktop::start();
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let (client, server) = UnixStream::pair().unwrap();
    let (input, output) = server.into_split();
    let socket = desktop.socket();
    tokio::spawn(async move { andromeda_agentd::front::serve(input, output, &socket).await.unwrap() });
    let mut mcp = Lines::new(client);
    let init = json!({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"clientInfo":{"name":"Claude Code"}}});
    assert!(mcp.request(&init).await["result"]["instructions"].as_str().unwrap().contains("use_desktop"));
    let list = json!({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"windows"}});
    let denied = mcp.request(&list).await;
    assert_eq!(denied["result"]["isError"], true);
    assert!(denied["result"]["content"][0]["text"].as_str().unwrap().contains("call use_desktop"));
    mcp.send(&json!({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"use_desktop","arguments":{"reason":"take notes"}}})).await;
    let asking = state(&mut shell, "asking").await;
    assert_eq!(asking["name"], "Claude Code");
    assert_eq!(asking["reason"], "take notes");
    assert!(ok(&answer(&mut shell, "allow", "windows").await));
    assert!(mcp.recv().await["result"]["content"][0]["text"].as_str().unwrap().contains("windows"));
    state(&mut shell, "running").await;
    mcp.send(&list).await;
    let call = provider.recv().await;
    provider.send(&json!({"op":"result","id":call["id"],"ok":true,"value":windows()})).await;
    let result = mcp.recv().await;
    let text = result["result"]["content"][0]["text"].as_str().unwrap();
    assert!(text.contains("one") && !text.contains("secret"));
    drop(mcp);
    assert_eq!(shell.recv().await, json!({"agents":[]}));
}
