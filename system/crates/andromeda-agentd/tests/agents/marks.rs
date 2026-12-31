use std::collections::BTreeSet;

use serde_json::{Value, json};

use super::{Desktop, Lines, accept, act, action, allow, answer, hello, ok, state, within};

const PASSWORDS: &str = "org.keepassxc.KeePassXC";
const SOCKET: &str = "andromeda-provider-wayland-0.sock";

/// What the user sees must follow from what the user allowed.
#[derive(Default)]
struct Model {
    windows: Vec<(String, &'static str)>,
    opened: u32,
    access: Access,
    at: Option<String>,
}

#[derive(Default, PartialEq)]
enum Access {
    #[default]
    None,
    Running(Scope),
    Paused(Scope),
}

#[derive(Clone, PartialEq)]
enum Scope {
    All,
    Picked(BTreeSet<String>),
}

impl Model {
    fn list(&self) -> Value {
        self.windows.iter().map(|(id, app)| json!({"id":id,"app_id":app})).collect()
    }

    fn reaches(&self, id: &str) -> bool {
        let Access::Running(scope) = &self.access else { return false };
        self.windows.iter().any(|(w, app)| w == id && *app != PASSWORDS)
            && match scope {
                Scope::All => true,
                Scope::Picked(ids) => ids.contains(id),
            }
    }

    fn marks(&self) -> Value {
        if !matches!(self.access, Access::Running(_)) {
            return json!([]);
        }
        let windows: Vec<_> = self.windows.iter().map(|(id, _)| id).filter(|id| self.reaches(id)).collect();
        json!([{"windows":windows,"at":self.at}])
    }

    fn open(&mut self, app: &'static str) {
        self.opened += 1;
        self.windows.push((format!("w{}", self.opened), app));
    }

    fn close(&mut self, index: usize) {
        let (id, _) = self.windows.remove(index);
        if let Access::Running(Scope::Picked(ids)) | Access::Paused(Scope::Picked(ids)) = &mut self.access {
            ids.remove(&id);
            if ids.is_empty() {
                self.end();
            }
        }
    }

    fn end(&mut self) {
        self.access = Access::None;
        self.at = None;
    }
}

struct Compositor {
    lines: Lines,
    seq: u64,
    marks: Value,
}

impl Compositor {
    async fn connect(desktop: &Desktop, model: &Model) -> Self {
        let mut lines = accept(&desktop.bind(SOCKET)).await;
        let mut manifest = hello("host");
        manifest["provider"] = "compositor".into();
        let actions = manifest["actions"].as_array_mut().unwrap();
        actions.push(action("window.focus", &json!([{"name":"id","type":"id","required":true}])));
        let mut entry = action("window.marks", &json!([{"name":"agents","type":"list<AgentWindows>","required":true}]));
        entry["internal"] = true.into();
        actions.push(entry);
        lines.send(&manifest).await;
        lines.send(&json!({"op":"snapshot","seq":0,"state":{"windows":model.list()}})).await;
        Self { lines, seq: 0, marks: json!([]) }
    }

    async fn windows(&mut self, model: &Model) {
        self.seq += 1;
        self.lines.send(&json!({"op":"event","seq":self.seq,"delta":{"windows":model.list()}})).await;
    }

    async fn serve(&mut self) {
        let call = self.lines.recv().await;
        if call["action"] == "window.marks" {
            self.marks = call["args"]["agents"].clone();
            for agent in self.marks.as_array_mut().unwrap() {
                for who in ["agent", "name"] {
                    assert!(agent.as_object_mut().unwrap().remove(who).is_some_and(|n| n.is_string()));
                }
            }
        }
        self.lines.send(&json!({"op":"result","id":call["id"],"ok":true,"value":[]})).await;
    }
}

#[tokio::test]
async fn marks_follow_from_what_the_user_allows() {
    let mut random = 7_u64;
    let mut pick = |n: usize| {
        random = random.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1_442_695_040_888_963_407);
        usize::try_from(random >> 33).unwrap() % n
    };
    let desktop = Desktop::start();
    let mut model = Model::default();
    for app in ["one", "two", PASSWORDS] {
        model.open(app);
    }
    let mut compositor = Compositor::connect(&desktop, &model).await;
    let mut shell = desktop.watch().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    for step in 0..400 {
        match pick(9) {
            0 | 1 if model.access == Access::None => {
                let all = pick(2) == 0;
                allow(&mut shell, &mut client, if all { "all" } else { "windows" }).await;
                let picked = ["w1", "w2"].map(str::to_owned).into();
                model.access = Access::Running(if all { Scope::All } else { Scope::Picked(picked) });
            }
            2 => {
                if let Access::Running(scope) = &model.access {
                    model.access = Access::Paused(scope.clone());
                    assert!(ok(&answer(&mut shell, "pause", "").await));
                    state(&mut shell, "paused").await;
                }
            }
            3 | 4 => {
                if let Access::Paused(scope) = &model.access {
                    model.access = Access::Running(scope.clone());
                    assert!(ok(&answer(&mut shell, "resume", "").await));
                }
            }
            5 if model.access != Access::None && pick(4) == 0 => {
                assert!(ok(&answer(&mut shell, "stop", "").await));
                model.end();
            }
            6 => {
                if model.windows.len() > 2 && pick(2) == 0 {
                    // The two that can be picked stay for most of the run.
                    let first = if step < 300 { 2 } else { 0 };
                    model.close(first + pick(model.windows.len() - first));
                } else {
                    model.open(["one", PASSWORDS][pick(2)]);
                }
                compositor.windows(&model).await;
            }
            7 if !model.windows.is_empty() && matches!(model.access, Access::Running(_)) => {
                let id = model.windows[pick(model.windows.len())].0.clone();
                client.send(&act("window.focus", json!({"id":id}))).await;
                if model.reaches(&id) {
                    model.at = Some(id);
                    let reply = tokio::select! {
                        reply = client.recv() => reply,
                        () = async { loop { compositor.serve().await } } => unreachable!(),
                    };
                    assert!(ok(&reply), "{reply}");
                } else {
                    assert_eq!(client.recv().await["error"]["code"], "not_found");
                }
            }
            8 if pick(4) == 0 => {
                // One that starts anew binds its own socket.
                drop(compositor);
                std::fs::remove_file(desktop.dir.path().join(SOCKET)).unwrap();
                // A compositor that goes takes its windows along, and with them the access to picked ones.
                if matches!(&model.access, Access::Running(Scope::Picked(_)) | Access::Paused(Scope::Picked(_))) {
                    model.end();
                }
                compositor = Compositor::connect(&desktop, &model).await;
            }
            _ => {}
        }
        let mut known = desktop.client().await;
        within("the window list", async {
            while known.request(&json!({"op":"state"})).await["value"]["windows"] != model.list() {}
        })
        .await;
        let expected = model.marks();
        if compositor.marks != expected {
            let what = format!("step {step}: marks {expected}");
            within(&what, async {
                while compositor.marks != expected {
                    compositor.serve().await;
                }
            })
            .await;
        }
    }
}
