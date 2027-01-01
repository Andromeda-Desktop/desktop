use std::fs;

use serde_json::{Value, json};

use super::{Desktop, act, allow, answer, ok, state};

/// The steps of each session with one, the oldest first, as (window, result).
#[derive(Default)]
struct Model {
    ended: Vec<Vec<(String, String)>>,
    running: Option<Vec<(String, String)>>,
}

impl Model {
    fn shown(&self) -> Vec<Value> {
        let ended = self.ended.iter().map(|steps| (steps, false));
        let sessions = ended.chain(self.running.iter().map(|steps| (steps, true)));
        sessions
            .filter(|(steps, _)| !steps.is_empty())
            .map(|(steps, live)| json!({"live":live,"steps":steps}))
            .collect()
    }
}

#[tokio::test]
async fn history_holds_what_was_done_and_nothing_deleted_comes_back() {
    let home = tempfile::tempdir().unwrap();
    let desktop = Desktop::with_state(Some(home.path()));
    let mut provider = desktop.compositor().await;
    let mut shell = desktop.watch().await;
    let mut settings = desktop.client().await;
    let _owner = desktop.agent().await;
    let mut client = desktop.client().await;
    let mut model = Model::default();
    let mut seed = 7_u64;
    let mut pick = |n: u64| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed % n
    };
    for turn in 0..300 {
        match (pick(8), model.running.take()) {
            (0, None) => {
                allow(&mut shell, &mut client, "windows").await;
                model.running = Some(Vec::new());
            }
            (1, Some(steps)) => {
                assert!(ok(&answer(&mut shell, "stop", "").await));
                state(&mut shell, "none").await;
                model.ended.push(steps);
            }
            (2, running) => {
                assert!(ok(&settings.request(&json!({"op":"delete_history"})).await));
                model.ended.clear();
                model.running = running.map(|_| Vec::new());
            }
            (3, running) => {
                model.running = running;
                let list = settings.request(&json!({"op":"history"})).await;
                let sessions = list["value"]["sessions"].as_array().unwrap();
                if let Some(oldest) = sessions.last() {
                    let one = json!({"op":"delete_history","session":oldest["session"]});
                    assert!(ok(&settings.request(&one).await));
                    let slot = model.ended.iter_mut().find(|steps| !steps.is_empty());
                    slot.or(model.running.as_mut()).unwrap().clear();
                }
            }
            (4.., Some(mut steps)) => {
                let window = if pick(2) == 0 { "w1" } else { "w2" };
                client.send(&act("window.focus", json!({"id":window}))).await;
                let call = provider.recv().await;
                let fine = pick(3) > 0;
                let mut result = json!({"op":"result","id":call["id"],"ok":fine});
                if !fine {
                    result["error"] = json!({"code":"conflict","message":"busy","hint":"","example":""});
                }
                provider.send(&result).await;
                assert_eq!(ok(&client.recv().await), fine);
                steps.push((window.to_owned(), if fine { "done" } else { "failed" }.to_owned()));
                model.running = Some(steps);
            }
            (_, running) => model.running = running,
        }

        let mut shown = Vec::new();
        let list = settings.request(&json!({"op":"history"})).await;
        for session in list["value"]["sessions"].as_array().unwrap().iter().rev() {
            assert_eq!(session["scope"], "windows");
            let read = settings.request(&json!({"op":"history_session","session":session["session"]})).await;
            let steps = read["value"]["steps"].as_array().unwrap();
            let steps: Vec<_> = steps.iter().map(|s| json!([window(&s["app"]), s["result"]])).collect();
            shown.push(json!({"live":session["live"],"steps":steps}));
        }
        assert_eq!(shown, model.shown(), "after event {turn}");
    }

    let mut settings = desktop.client().await;
    assert!(!ok(&settings.request(&json!({"op":"history_session","session":"../rules"})).await));
    assert!(!ok(&settings.request(&json!({"op":"delete_history","session":7})).await));
    assert!(ok(&settings.request(&json!({"op":"delete_history"})).await));
    assert!(!fs::exists(home.path().join("andromeda/agents/history")).unwrap());
}

fn window(app: &Value) -> &'static str {
    if app == "one" { "w1" } else { "w2" }
}
