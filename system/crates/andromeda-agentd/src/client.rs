use std::io;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use futures_util::{StreamExt, stream::FuturesUnordered};
use serde_json::{Map, Value, json};
use tokio::io::{AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::unix::OwnedWriteHalf;
use tokio::net::{UnixListener, UnixStream};

use crate::agents::{Agents, Grant, Watcher};
use crate::desktop;
use crate::idl::SCHEMA_VERSION;
use crate::input;
use crate::look;
use crate::pictures::Pictures;
use andromeda_rt::ipc::{Line, accept_peer, read_line};

use crate::proto::{Code, MAX_LINE, err, error_object, failed, ok};
use crate::reach::Reach;
use crate::registry::{Call, Route, Shared};

pub const CALL_TIMEOUT: Duration = Duration::from_secs(10);

const OPS_HINT: &str =
    r#"send one JSON object per line: {"op":"act","action":…,"args":{…}}, {"op":"state","path":…} or {"op":"help"}"#;

/// Clients connected at once; each holds a session task and its buffers.
const MAX_CLIENTS: usize = 64;

pub async fn serve(shared: Arc<Shared>, listener: UnixListener, dir: Arc<Path>) -> io::Result<()> {
    let mut clients = FuturesUnordered::new();
    loop {
        let peer = tokio::select! {
            peer = accept_peer(&listener) => peer?,
            _ = clients.next(), if !clients.is_empty() => continue,
        };
        if clients.len() >= MAX_CLIENTS {
            log::warn!("refused pid {}: {MAX_CLIENTS} clients connected", peer.pid);
            continue;
        }
        clients.push(session(&shared, peer.stream, peer.pid, &dir));
    }
}

async fn send(writer: &mut OwnedWriteHalf, reply: &Value) -> io::Result<()> {
    writer.write_all(format!("{reply}\n").as_bytes()).await
}

async fn session(shared: &Arc<Shared>, stream: UnixStream, pid: i32, dir: &Path) -> io::Result<()> {
    let (reader, mut writer) = stream.into_split();
    let mut reader = BufReader::new(reader);
    let mut pending = io::Cursor::new(Vec::new());
    let mut buf = Vec::new();
    let mut registration = None;
    let mut watcher: Option<Watcher<'_>> = None;
    let mut pictures = None;
    loop {
        let line = {
            let mut input = (&mut pending).chain(&mut reader);
            let mut read = std::pin::pin!(read_line(&mut input, &mut buf, MAX_LINE));
            if let Some(watch) = &mut watcher {
                loop {
                    tokio::select! {
                        biased;
                        result = &mut read => break result?,
                        list = watch.next(shared) => {
                            Pictures::refresh(&mut pictures, shared);
                            send(&mut writer, &list).await?;
                            if list["agents"].as_array().is_some_and(Vec::is_empty) { return Ok(()) }
                        },
                        picture = Pictures::next(&mut pictures, shared, dir) => send(&mut writer, &picture).await?,
                    }
                }
            } else {
                read.await?
            }
        };
        let request: Value = match line {
            Line::Complete => match serde_json::from_slice(&buf) {
                Ok(value) => value,
                Err(e) => {
                    send(&mut writer, &invalid(&format!("request is not JSON: {e}"))).await?;
                    continue;
                }
            },
            Line::TooLong => {
                send(&mut writer, &invalid(&format!("request line is longer than {MAX_LINE} bytes"))).await?;
                continue;
            }
            Line::Eof => return Ok(()),
        };
        let op = request["op"].as_str().unwrap_or_default();
        let reply = match op {
            "watch_agents"
                if registration.is_none() && request.get("agent").is_none() && shared.agents.is_shell(pid) =>
            {
                watcher.insert(shared.agents.watch(shared)).snapshot(shared)
            }
            "answer" if watcher.is_some() => Agents::answer(shared, &request),
            "pictures" if watcher.is_some() => Pictures::request(&mut pictures, shared, &request),
            "watch_agents" | "answer" | "pictures" => {
                err(Code::PermissionDenied, "only the watching shell can do that", "", "")
            }
            "rules" | "set_rules" | "forget_program" | "history" | "history_session" | "delete_history" => {
                if registration.is_some() || !shared.agents.is_shell(pid) {
                    err(Code::PermissionDenied, "only the shell can do that", "", "")
                } else {
                    settings(&shared.agents, op, &request).await
                }
            }
            _ if watcher.is_some() => invalid("a watcher can only answer"),
            "agent" if registration.is_none() => {
                let name = request["name"].as_str().unwrap_or_default();
                let agent = shared.agents.register(pid, name);
                let reply = ok(json!({"agent":agent.id}));
                registration = Some(agent);
                reply
            }
            "agent" => err(Code::Conflict, "already registered", "", ""),
            "access" | "act" | "state" | "help" => {
                let id = request
                    .get("agent")
                    .map(|v| v.as_str().unwrap_or_default())
                    .or_else(|| registration.as_ref().map(|r| r.id.as_str()));
                let call = handle(shared, pid, id, op, &request, dir);
                if op == "access" || registration.is_some() {
                    tokio::select! {
                        result = call => result,
                        closed = disconnected(&mut reader,&mut pending) => return closed,
                    }
                } else {
                    call.await
                }
            }
            _ => invalid("unknown op"),
        };
        send(&mut writer, &reply).await?;
    }
}

async fn disconnected(
    reader: &mut (impl tokio::io::AsyncRead + Unpin),
    pending: &mut io::Cursor<Vec<u8>>,
) -> io::Result<()> {
    let consumed = usize::try_from(pending.position()).map_err(io::Error::other)?;
    pending.get_mut().drain(..consumed);
    pending.set_position(0);
    while reader.read_buf(pending.get_mut()).await? != 0 {
        if pending.get_ref().len() > MAX_LINE + 1 {
            return Err(io::Error::other("too many pending request bytes"));
        }
    }
    Ok(())
}

/// What Settings asks about agents.
async fn settings(agents: &Agents, op: &str, request: &Value) -> Value {
    let unavailable = || err(Code::Unavailable, "the history cannot be reached", "", "");
    let session = request["session"].as_str();
    match op {
        "rules" => agents.rules(),
        "set_rules" => agents.set_rules(request),
        "forget_program" => agents.forget_program(request),
        "history" => agents.history.list().await.map_or_else(unavailable, ok),
        "history_session" => match agents.history.read(session.unwrap_or_default()).await {
            Some(session) => ok(session),
            None => err(Code::NotFound, "that session is no longer kept", "", ""),
        },
        // Without a session all of them go, so a wrong name must not read as none.
        "delete_history" if session.is_some() || request.get("session").is_none() => {
            if agents.history.delete(session).await { ok(Value::Null) } else { unavailable() }
        }
        _ => invalid("session must be a string"),
    }
}

fn invalid(message: &str) -> Value {
    err(Code::InvalidArgument, message, OPS_HINT, "andromeda help --json")
}

async fn handle(shared: &Arc<Shared>, pid: i32, id: Option<&str>, op: &str, request: &Value, dir: &Path) -> Value {
    if op == "access" {
        let Some(reason) = request["reason"].as_str() else { return invalid("access needs a reason") };
        return Agents::access(shared, pid, id.unwrap_or_default(), reason).await;
    }
    let grant = match id.map(|id| Agents::grant(shared, pid, id)).transpose() {
        Ok(grant) => grant,
        Err(reply) => return reply,
    };
    let registry = grant.as_ref().map_or(shared, |g| &g.registry);
    let reach = grant.as_ref().map(|g| &g.reach);
    let display = grant.as_ref().and_then(|g| g.display.as_deref());
    let reply = match op {
        "act" => {
            let action = request["action"].as_str().unwrap_or_default();
            let target = request["args"]["id"].as_str();
            if matches!(reach, Some(Reach::Picked(_)))
                && action != "window.list"
                && (!action.starts_with("window.") || target.is_none())
            {
                return err(Code::PermissionDenied, "only selected windows are available", "", "");
            }
            if let (Some(reach), Some(window)) = (reach, target)
                && action.starts_with("window.")
                && !registry.reachable(reach, window)
            {
                return missing_window(window);
            }
            let reply = act(shared, request, dir, id, grant.as_ref()).await;
            match reach {
                Some(reach @ (Reach::Picked(_) | Reach::All)) => filter_reply(reply, reach, action, target),
                Some(Reach::Own) | None => reply,
            }
        }
        "state" => match request.get("path") {
            None | Some(Value::Null) => registry.state("", reach),
            Some(Value::String(path)) => registry.state(path, reach),
            Some(_) => invalid("path must be a string"),
        },
        "help" => {
            let mut reply = registry.help();
            if let Some(actions) = reply["value"]["actions"].as_array_mut() {
                actions.extend(display.is_some().then(|| desktop::OPEN.raw.clone()));
                if grant.is_some() {
                    actions.push(input::ENTRY.raw.clone());
                } else {
                    actions.retain(|a| a["name"] != look::NAME);
                }
            }
            reply
        }
        _ => invalid("unknown op"),
    };
    if let (Some(grant), Some(id)) = (grant, id)
        && grant.changes.has_changed().unwrap_or(true)
    {
        return Agents::grant(shared, pid, id)
            .err()
            .unwrap_or_else(|| err(Code::Cancelled, "desktop access changed", "", ""));
    }
    reply
}

fn missing_window(id: &str) -> Value {
    err(Code::NotFound, &format!("no window {id}"), "", "")
}

fn filter_reply(mut reply: Value, reach: &Reach, action: &str, target: Option<&str>) -> Value {
    if reply["ok"] != true {
        // Hints name windows by id alone, which tells an agent with all windows nothing.
        if matches!(reach, Reach::All) {
            return reply;
        }
        if reply["error"]["code"] == "not_found"
            && let Some(id) = target
        {
            return missing_window(id);
        }
        reply["error"]["hint"] = "".into();
        reply["error"]["example"] = "".into();
        return reply;
    }
    let filter = |windows: &mut Value| {
        if let Some(list) = windows.as_array_mut() {
            list.retain(|w| reach.sees(w));
        } else {
            *windows = json!([]);
        }
    };
    if action == "window.list" {
        filter(&mut reply["value"]);
    }
    let mut windows = reply["changed"].get_mut("windows").map(Value::take).unwrap_or_default();
    if matches!(reach, Reach::Picked(_)) || !reply["changed"].is_object() {
        reply["changed"] = json!({});
    }
    if windows.is_array() {
        filter(&mut windows);
        reply["changed"]["windows"] = windows;
    }
    reply
}

async fn act(shared: &Shared, request: &Value, dir: &Path, id: Option<&str>, grant: Option<&Grant>) -> Value {
    let Some(action) = request.get("action").and_then(Value::as_str) else {
        return invalid("act needs an action name");
    };
    let empty = Map::new();
    let args = match request.get("args") {
        None | Some(Value::Null) => &empty,
        Some(Value::Object(args)) => args,
        Some(_) => return invalid("args must be an object"),
    };
    let step = grant.and_then(|g| {
        let window = args.get("id").and_then(Value::as_str);
        g.record.step(action, args, window.map(|id| g.registry.names(id)).unwrap_or_default())
    });
    let reply = perform(shared, action, args, dir, id, grant).await;
    if let Some(step) = step {
        step.end(&reply);
    }
    reply
}

async fn perform(
    shared: &Shared,
    action: &str,
    args: &Map<String, Value>,
    dir: &Path,
    id: Option<&str>,
    grant: Option<&Grant>,
) -> Value {
    if action == "app.open"
        && let Some(display) = grant.and_then(|g| g.display.as_deref())
    {
        return desktop::open(dir, display, args).await;
    }
    if action == input::NAME {
        let (Some(id), Some(grant)) = (id, grant) else {
            return err(Code::PermissionDenied, "clicking and typing needs desktop access", "ask for access first", "");
        };
        if let Some(window) = args.get("id").and_then(Value::as_str) {
            shared.agents.acted(id, grant, window);
        }
        return input::run(dir, args, id, grant).await.unwrap_or_else(|e| e);
    }
    if action == look::NAME && grant.is_none() {
        return err(Code::PermissionDenied, "seeing a window needs desktop access", "ask for access first", "");
    }
    let registry = grant.map_or(shared, |g| &g.registry);
    let route = match registry.route(action, args) {
        Ok(route) => route,
        Err(reply) => return reply,
    };
    if let (Some(id), Some(grant), Some(window)) = (id, grant, args.get("id").and_then(Value::as_str))
        && action.starts_with("window.")
        && action != "window.list"
    {
        shared.agents.acted(id, grant, window);
    }
    match route {
        Route::Provider(call) => invoke(registry, action, call).await,
        Route::Look(link, gate) => look::run(registry, link, gate, dir, args, grant).await.unwrap_or_else(|e| e),
    }
}

struct Pending<'a> {
    shared: &'a Shared,
    call: Call,
}

impl Drop for Pending<'_> {
    fn drop(&mut self) {
        if !self.call.reply.is_terminated() {
            self.shared.cancel(&self.call);
        }
    }
}

pub async fn invoke(shared: &Shared, action: &str, call: Call) -> Value {
    let mut pending = Pending { shared, call };
    let call = &mut pending.call;
    let unavailable = |message: &str| {
        err(Code::Unavailable, message, "retry when the provider is back", &format!("andromeda act {action}"))
    };
    match tokio::time::timeout(CALL_TIMEOUT, &mut call.reply).await {
        Ok(Ok(result)) => reply_from(result),
        Ok(Err(_)) => unavailable(&format!("provider {} closed during the call", call.link.provider)),
        Err(_) => {
            unavailable(&format!("provider {} sent no result in {} s", call.link.provider, CALL_TIMEOUT.as_secs()))
        }
    }
}

fn reply_from(result: Value) -> Value {
    let mut fields = match result {
        Value::Object(fields) => fields,
        _ => Map::new(),
    };
    if fields.get("ok") == Some(&Value::Bool(true)) {
        let value = fields.remove("value").unwrap_or(Value::Null);
        let changed = fields.remove("changed").unwrap_or_else(|| json!({}));
        return json!({ "ok": true, "value": value, "changed": changed, "schema_version": SCHEMA_VERSION });
    }
    match fields.remove("error") {
        Some(error @ Value::Object(_)) => failed(error),
        _ => failed(error_object(Code::Unavailable, "the provider failed without an error object", "", "")),
    }
}
