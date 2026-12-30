use std::path::Path;

use serde_json::{Map, Value, json};

use super::{ask, failure, signature};

const USAGE: &str = "\
usage: andromeda act <action> [--arg value]...   run an action
       andromeda state [path]                    read the desktop's state, such as windows or workspaces.ws2
       andromeda actions [--json]                list the actions

exit codes: 2 invalid argument, 3 not found, 4 permission denied, 5 unavailable, 6 conflict, 7 cancelled";

pub async fn run(command: &str, args: &[String], socket: &Path) -> i32 {
    if args.iter().any(|a| a == "--help" || a == "-h") {
        println!("{USAGE}");
        return 0;
    }
    let result = match (command, args) {
        ("act", [action, rest @ ..]) => act(action, rest, socket).await,
        ("state", []) => ask(socket, &json!({ "op": "state" })).await,
        ("state", [path]) => ask(socket, &json!({ "op": "state", "path": path })).await,
        ("actions", []) => return list(socket).await,
        ("actions", [json]) if json == "--json" => ask(socket, &json!({ "op": "help" })).await,
        _ => {
            eprintln!("{USAGE}");
            return 2;
        }
    };
    finish(result)
}

fn finish(result: anyhow::Result<Value>) -> i32 {
    match result {
        Ok(reply) if reply["ok"] == true => {
            println!("{}", reply["value"]);
            0
        }
        Ok(reply) => {
            eprintln!("error: {}", failure(&reply));
            match reply["error"]["code"].as_str() {
                Some("invalid_argument") => 2,
                Some("not_found") => 3,
                Some("permission_denied") => 4,
                Some("unavailable") => 5,
                Some("conflict") => 6,
                Some("cancelled") => 7,
                _ => 1,
            }
        }
        Err(e) => {
            eprintln!("error: {e:#}");
            5
        }
    }
}

async fn list(socket: &Path) -> i32 {
    match ask(socket, &json!({ "op": "help" })).await {
        Ok(help) if help["ok"] == true => {
            for action in help["value"]["actions"].as_array().into_iter().flatten() {
                println!("{}", signature(action));
            }
            0
        }
        other => finish(other),
    }
}

async fn act(action: &str, words: &[String], socket: &Path) -> anyhow::Result<Value> {
    let help = ask(socket, &json!({ "op": "help" })).await?;
    let types = help["value"]["actions"].as_array().into_iter().flatten().find(|a| a["name"] == action);
    let type_of = |name: &str| {
        let args = types.and_then(|a| a["args"].as_array()).into_iter().flatten();
        args.into_iter().find(|a| a["name"] == name).and_then(|a| a["type"].as_str()).unwrap_or("string")
    };
    let mut args = Map::new();
    let mut words = words.iter();
    while let Some(word) = words.next() {
        let Some(name) = word.strip_prefix("--") else {
            anyhow::bail!("expected --arg value, got {word}");
        };
        let (name, value) = match name.split_once('=') {
            Some((name, value)) => (name, value),
            None => (name, words.next().ok_or_else(|| anyhow::anyhow!("--{name} needs a value"))?.as_str()),
        };
        args.insert(name.to_owned(), typed(type_of(name), value));
    }
    ask(socket, &json!({ "op": "act", "action": action, "args": args })).await
}

/// A word that does not fit `ty` stays a string, and the broker says what the argument must be.
fn typed(ty: &str, word: &str) -> Value {
    let ty = ty.strip_prefix("optional<").and_then(|t| t.strip_suffix('>')).unwrap_or(ty);
    match ty {
        "string" | "id" => word.into(),
        _ => serde_json::from_str(word).unwrap_or_else(|_| word.into()),
    }
}
