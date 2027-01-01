//! What a person or an agent runs: `andromeda act`, `state`, `actions` and `mcp`, all clients of the broker's socket.

mod cli;
mod mcp;

use std::path::Path;

use anyhow::{Context, Result};
use serde_json::Value;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixStream;

pub use mcp::serve;

const START_HINT: &str = "it runs in an Andromeda session unless the user turned it off; they can turn it on with `systemctl --user unmask andromeda-agentd.socket andromeda-agentd.service` and `systemctl --user start andromeda-agentd.socket`";

/// The exit code of `command`.
pub async fn run(command: &str, args: &[String], socket: &Path) -> i32 {
    if command != "mcp" {
        return cli::run(command, args, socket).await;
    }
    if !args.is_empty() {
        eprintln!("usage: andromeda mcp\n\nServes this desktop to an agent as an MCP server on stdin and stdout.");
        return 2;
    }
    match serve(tokio::io::stdin(), tokio::io::stdout(), socket).await {
        Ok(()) => 0,
        Err(e) => {
            eprintln!("error: {e:#}");
            1
        }
    }
}

/// One request on a connection of its own, so calls that wait hold up no other.
async fn ask(socket: &Path, request: &Value) -> Result<Value> {
    exchange(&mut connect(socket).await?, request).await
}

async fn connect(socket: &Path) -> Result<UnixStream> {
    UnixStream::connect(socket)
        .await
        .with_context(|| format!("no agent broker listens on {}; {START_HINT}", socket.display()))
}

async fn exchange(stream: &mut UnixStream, request: &Value) -> Result<Value> {
    stream.write_all(format!("{request}\n").as_bytes()).await?;
    let mut line = String::new();
    BufReader::new(stream).read_line(&mut line).await?;
    serde_json::from_str(&line).context("the agent broker closed the connection")
}

/// `name(arg: type, optional?: type): description` for one action of `help`.
fn signature(action: &Value) -> String {
    let args: Vec<String> = action["args"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|arg| {
            let ty = arg["type"].as_str().unwrap_or_default();
            let ty = ty.strip_prefix("optional<").and_then(|t| t.strip_suffix('>')).unwrap_or(ty);
            let optional = if arg["required"] == true { "" } else { "?" };
            format!("{}{optional}: {ty}", arg["name"].as_str().unwrap_or_default())
        })
        .collect();
    let sensitive = if action["sensitive"] == true { " [sensitive]" } else { "" };
    format!(
        "{}({}){sensitive}: {}",
        action["name"].as_str().unwrap_or_default(),
        args.join(", "),
        action["description"].as_str().unwrap_or_default()
    )
}

/// The error of a failed reply in one line, with its hint.
fn failure(reply: &Value) -> String {
    let error = &reply["error"];
    let text = |key: &str| error[key].as_str().unwrap_or_default();
    let mut line = format!("{}: {}", text("code"), text("message"));
    if !text("hint").is_empty() {
        line.push_str("; ");
        line.push_str(text("hint"));
    }
    line
}
