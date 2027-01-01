use std::process::Stdio;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use serde_json::json;
use tokio::io::{AsyncBufReadExt, BufReader};
use tokio::net::UnixListener;
use tokio::process::Command;
use zbus::OwnedObjectPath;

use super::{Lines, accept, capture, changes, decode, look, manifest};
use crate::{allowed, within};

const REGISTRY: &str = "org.a11y.atspi.Registry";
const ROOT: &str = "/org/a11y/atspi/accessible/root";
const LAUNCHER: &str = "/org/a11y/bus";

struct Status(bool);

#[zbus::interface(name = "org.a11y.Status")]
impl Status {
    #[zbus(property)]
    fn is_enabled(&self) -> bool {
        self.0
    }
}

struct Launcher(String, Arc<AtomicBool>);

#[zbus::interface(name = "org.a11y.Bus")]
impl Launcher {
    async fn get_address(&self) -> &str {
        if self.1.load(Ordering::Relaxed) {
            std::future::pending::<()>().await;
        }
        &self.0
    }
}

#[derive(Clone, Copy)]
enum Tree {
    Basic,
    Broken,
    Document,
    Picture,
}

struct Accessible(&'static str, Tree);

#[zbus::interface(name = "org.a11y.atspi.Accessible")]
impl Accessible {
    #[zbus(property)]
    fn name(&self) -> &str {
        match self.0 {
            "/window" => "Editor",
            "/save" => "Save",
            "/password" => "secret",
            "/document" => "Notes",
            "/terminal" => "Shell",
            "/chart" => "Sales",
            _ => "container",
        }
    }

    fn get_state(&self) -> Vec<u32> {
        let focused = if self.0 == "/save" { 1 << 12 } else { 0 };
        vec![(1 << 25) | (1 << 8) | focused, 0]
    }

    fn get_children(&self) -> Vec<(String, OwnedObjectPath)> {
        let paths: &[&str] = match self.0 {
            ROOT if matches!(self.1, Tree::Broken) => &["/gone", "/missing_app", "/app"],
            ROOT => &["/app"],
            "/app" if matches!(self.1, Tree::Broken) => &["/missing_window", "/window"],
            "/app" => &["/window"],
            "/window" => &["/panel"],
            "/panel" => match self.1 {
                Tree::Basic => &["/save", "/password", "/edit"],
                Tree::Broken => &["/gone", "/no_component", "/save"],
                Tree::Document => &["/document"],
                Tree::Picture => &["/save", "/chart", "/terminal"],
            },
            _ => &[],
        };
        paths
            .iter()
            .map(|p| {
                let dest = if *p == "/gone" { "org.example.Gone" } else { REGISTRY };
                (dest.to_owned(), (*p).try_into().unwrap())
            })
            .collect()
    }

    fn get_role(&self) -> u32 {
        if self.0 == "/password" { 40 } else { 43 }
    }

    fn get_role_name(&self) -> &str {
        match self.0 {
            "/save" => "push button",
            "/edit" | "/document" => "text",
            "/terminal" => "terminal",
            "/chart" => "chart",
            _ => "panel",
        }
    }

    fn get_interfaces(&self) -> Vec<&str> {
        if matches!(self.0, "/edit" | "/password" | "/document" | "/terminal") {
            vec!["org.a11y.atspi.Text"]
        } else {
            vec![]
        }
    }
}

struct Component(&'static str);

#[zbus::interface(name = "org.a11y.atspi.Component")]
impl Component {
    fn get_extents(&self, coordinates: u32) -> (i32, i32, i32, i32) {
        assert_eq!(coordinates, 1);
        match self.0 {
            "/panel" | "/document" => (0, 0, 128, 128),
            _ => (10, 20, 80, 24),
        }
    }
}

struct Text(&'static str);

#[zbus::interface(name = "org.a11y.atspi.Text")]
impl Text {
    #[zbus(property)]
    fn character_count(&self) -> i32 {
        self.0.chars().count().try_into().unwrap()
    }

    fn get_text(&self, start: i32, end: i32) -> &str {
        assert_eq!((start, end), (0, 200));
        self.0
    }
}

struct Document(i32);

#[zbus::interface(name = "org.a11y.atspi.Text")]
impl Document {
    fn get_character_count(&self) -> i32 {
        self.0
    }

    fn get_text(&self, start: i32, end: i32) -> String {
        "old ".repeat(((end.min(self.0) - start) / 4).try_into().unwrap())
    }

    fn get_offset_at_point(&self, x: i32, y: i32, coordinates: u32) -> i32 {
        assert_eq!(coordinates, 1);
        assert!((32..64).contains(&x));
        match y {
            32..48 => self.0 - 30,
            48..64 => self.0 - 20,
            64..96 => self.0 - 10,
            _ => -1,
        }
    }

    fn get_string_at_offset(&self, offset: i32, granularity: u32) -> (&str, i32, i32) {
        assert_eq!(granularity, 3);
        let text = match self.0 - offset {
            30 => "first row",
            20 => "next row",
            10 => "last row",
            _ => panic!("unexpected offset"),
        };
        (text, offset, offset + 10)
    }
}

struct Fixture {
    dir: tempfile::TempDir,
    client: Lines,
    provider: Lines,
    hang: Arc<AtomicBool>,
    _bus: zbus::Connection,
    broker: tokio::process::Child,
    daemon: tokio::process::Child,
}

async fn start(tree: Tree) -> Fixture {
    let dir = tempfile::tempdir().unwrap();
    let mut daemon = Command::new("dbus-daemon")
        .args(["--session", "--nofork", "--print-address=1"])
        .stdout(Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .unwrap();
    let mut output = BufReader::new(daemon.stdout.take().unwrap()).lines();
    let address = within("bus address", output.next_line()).await.unwrap().unwrap();
    let hang = Arc::new(AtomicBool::new(false));
    let mut builder = zbus::connection::Builder::address(address.as_str())
        .name("org.a11y.Bus")
        .name(REGISTRY)
        .serve_at(LAUNCHER, Status(true))
        .serve_at(LAUNCHER, Launcher(address.clone(), hang.clone()))
        .serve_at("/no_component", Accessible("/no_component", tree))
        .serve_at("/document", Document(1000))
        .serve_at("/terminal", Text("old output"))
        .serve_at("/edit", Text("typed line"))
        .serve_at("/password", Text("secret"));
    for path in [ROOT, "/app", "/window", "/panel", "/save", "/edit", "/password", "/document", "/terminal", "/chart"] {
        builder = builder.serve_at(path, Accessible(path, tree)).serve_at(path, Component(path));
    }
    let bus = builder.build().await.unwrap();
    let listener = UnixListener::bind(dir.path().join("andromeda-provider-test.sock")).unwrap();
    let broker = Command::new(env!("CARGO_BIN_EXE_andromeda-agent-broker"))
        .env("DBUS_SESSION_BUS_ADDRESS", &address)
        .env("XDG_RUNTIME_DIR", dir.path())
        .env("XDG_STATE_HOME", dir.path())
        .env("ANDROMEDA_AGENT_SHELL", std::env::current_exe().unwrap())
        .env("RUST_LOG", "debug")
        .kill_on_drop(true)
        .spawn()
        .unwrap();
    let mut provider = accept(&listener).await;
    provider.send(&manifest()).await;
    let mut client = allowed(&dir.path().join("andromeda-agentd.sock")).await;
    within("provider hello", async {
        while client.request(&json!({"op":"help"})).await["value"]["providers"][0]["online"] != true {}
    })
    .await;
    Fixture { dir, client, provider, hang, _bus: bus, broker, daemon }
}

#[tokio::test]
async fn broken_apps_windows_and_children_leave_the_button_readable() {
    let mut f = start(Tree::Broken).await;
    let frame = capture(f.dir.path(), &changes(1), &vec![0; 128 * 512]);
    let reply = look(&mut f.client, &mut f.provider, json!({"id":"w1"}), &frame).await;
    assert_eq!(reply["value"]["parts"][0]["text"], json!(["button \"Save\" 10,20 80x24 focused"]));
    assert_eq!(reply["value"]["pixels"], 0);
}

#[tokio::test]
async fn long_text_uses_each_parts_rows_or_its_picture() {
    let mut f = start(Tree::Document).await;
    let mut change = changes(2);
    change["areas"] = json!([
        {"x":32,"y":32,"width":32,"height":32},
        {"x":32,"y":64,"width":32,"height":32},
        {"x":32,"y":96,"width":32,"height":32}
    ]);
    let frame = capture(f.dir.path(), &change, &vec![0; 128 * 512]);
    let reply = look(&mut f.client, &mut f.provider, json!({"id":"w1","since":1}), &frame).await;
    let parts = &reply["value"]["parts"];
    assert_eq!(parts[0]["text"], json!(["text \"first row\" 0,0 128x128", "text \"next row\" 0,0 128x128"]));
    assert_eq!(parts[1]["text"], json!(["text \"last row\" 0,0 128x128"]));
    assert!(parts[0].get("png").is_none() && parts[1].get("png").is_none());
    assert_eq!(parts[2]["text"], json!(["text \"Notes\" 0,0 128x128"]));
    assert_eq!(decode(&parts[2]).0, 48);
}

#[tokio::test]
async fn named_visuals_keep_the_picture_and_their_names() {
    let mut f = start(Tree::Picture).await;
    let frame = capture(f.dir.path(), &changes(1), &vec![0; 128 * 512]);
    let reply = look(&mut f.client, &mut f.provider, json!({"id":"w1"}), &frame).await;
    let part = &reply["value"]["parts"][0];
    assert_eq!(reply["value"]["pixels"], 128 * 128);
    assert_eq!(
        part["text"],
        json!(["button \"Save\" 10,20 80x24 focused", "chart \"Sales\" 10,20 80x24", "terminal \"Shell\" 10,20 80x24"])
    );
    assert_eq!(decode(part).0, 128);
}

#[tokio::test]
async fn text_hides_passwords_and_a_hung_bus_falls_back_to_png() {
    let Fixture { dir, mut client, mut provider, hang, _bus, mut broker, mut daemon } = start(Tree::Basic).await;
    let bytes = vec![0; 128 * 512];
    let frame = capture(dir.path(), &changes(1), &bytes);
    let reply = look(&mut client, &mut provider, json!({"id":"w1"}), &frame).await;
    assert!(!reply.to_string().contains("secret"));
    assert_eq!(reply["value"]["pixels"], 0);
    assert_eq!(
        reply["value"]["parts"][0]["text"],
        json!(["button \"Save\" 10,20 80x24 focused", "password field 10,20 80x24", "text \"typed line\" 10,20 80x24"])
    );
    hang.store(true, Ordering::Relaxed);
    let frame = capture(dir.path(), &changes(2), &bytes);
    let reply =
        tokio::time::timeout(Duration::from_millis(600), look(&mut client, &mut provider, json!({"id":"w1"}), &frame))
            .await
            .unwrap();
    let part = &reply["value"]["parts"][0];
    assert!(part.get("text").is_none());
    assert_eq!(decode(part).0, 128);
    broker.kill().await.unwrap();
    daemon.kill().await.unwrap();
}
