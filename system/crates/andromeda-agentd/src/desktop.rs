use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock};
use std::time::Duration;

use andromeda_rt::ipc::{Line, check_peer, read_line};
use anyhow::{Context, Result, bail, ensure};
use serde_json::{Map, Value, json};
use tokio::io::{AsyncWriteExt, BufReader};
use tokio::net::UnixStream;
use tokio::sync::{oneshot, watch};
use tokio::time::timeout;

use crate::agents::Agents;
use crate::idl::ActionEntry;
use crate::proto::{Code, MAX_LINE, err, failed, ok};
use crate::provider;
use crate::registry::Shared;

pub struct Desktop {
    pub display: String,
    pub registry: Arc<Shared>,
    number: u64,
    socket: PathBuf,
    _stop: oneshot::Sender<()>,
}

impl Desktop {
    /// The stop key freezes a hidden desktop and only its user lets it go on. One that is not frozen stays as it is.
    pub fn thaw(&self) {
        let (socket, number) = (self.socket.clone(), self.number.to_string());
        tokio::spawn(async move {
            if let Err(e) = ipc(&socket, "agent-session-resume", &number).await {
                log::debug!("resuming session {number}: {e}");
            }
        });
    }
}

pub static OPEN: LazyLock<ActionEntry> = LazyLock::new(|| {
    ActionEntry::parse(json!({
        "name":"app.open", "description":"Start an app on your separate desktop.",
        "args":[{"name":"command","type":"string","required":true,"example":"foot"}],
        "provider":"broker","available":true
    }))
    .unwrap_or_else(|e| panic!("bad app.open entry: {e}"))
});

async fn ipc(path: &Path, cmd: &str, arg: &str) -> Result<Value> {
    let request = json!({"cmd":cmd, "arg":arg});
    timeout(Duration::from_secs(15), async {
        let mut stream = UnixStream::connect(path).await?;
        check_peer(&stream)?;
        stream.write_all(format!("{request}\n").as_bytes()).await?;
        let mut buf = Vec::new();
        ensure!(
            matches!(read_line(&mut BufReader::new(stream), &mut buf, MAX_LINE).await?, Line::Complete),
            "missing compositor reply"
        );
        let mut reply: Value = serde_json::from_slice(&buf)?;
        if let Some(error) = reply["err"].as_str() {
            bail!("{error}");
        }
        Ok(reply.get_mut("ok").context("invalid compositor reply")?.take())
    })
    .await
    .context("compositor did not answer")?
}

pub async fn open(dir: &Path, display: &str, args: &Map<String, Value>) -> Value {
    if let Err(e) = OPEN.check_args(args) {
        return failed(e);
    }
    let command = args["command"].as_str().unwrap_or_default();
    let path = dir.join(format!("andromeda-{display}.sock"));
    match ipc(&path, "msg", &format!("spawn:{command}")).await {
        Ok(value) => ok(value),
        Err(e) => err(Code::Unavailable, &e.to_string(), "", ""),
    }
}

pub async fn run(shared: Arc<Shared>, id: String, changes: watch::Receiver<()>, _session: watch::Receiver<()>) {
    if changes.has_changed().unwrap_or(true) {
        return;
    }
    let Some(socket) = shared.compositor_socket("andromeda-") else {
        shared.agents.started(&id, &changes, Err("the compositor is not connected".into()));
        return;
    };
    let result = ipc(&socket, "agent-session-start", "1920x1080").await.and_then(|reply| {
        let number = reply["id"].as_u64().context("missing session id")?;
        Ok((number, reply))
    });
    let (number, reply) = match result {
        Ok(started) => started,
        Err(e) => {
            shared.agents.started(&id, &changes, Err(e.to_string()));
            return;
        }
    };
    if let Some(display) = reply["display"].as_str().filter(|s| s.starts_with("wayland-agent-") && !s.contains('/')) {
        let path = socket.with_file_name(format!("andromeda-provider-{display}.sock"));
        if let Err(e) = serve(&shared, &id, &changes, display, &path, (number, &socket)).await {
            shared.agents.started(&id, &changes, Err(e.to_string()));
        }
    } else {
        shared.agents.started(&id, &changes, Err("invalid hidden display".into()));
    }
    if let Err(e) = ipc(&socket, "agent-session-end", &number.to_string()).await {
        log::warn!("ending session {number}: {e}");
    }
}

async fn serve(
    shared: &Shared,
    id: &str,
    changes: &watch::Receiver<()>,
    display: &str,
    path: &Path,
    (number, socket): (u64, &Path),
) -> Result<()> {
    let registry = Arc::new(Shared::new(Agents::default()));
    let mut ready = registry.subscribe();
    let mut cancelled = changes.clone();
    let mut link = std::pin::pin!(provider::serve(&registry, path, &shared.agents));
    tokio::select! {
        biased;
        _ = cancelled.changed() => return Ok(()),
        () = &mut link => bail!("hidden desktop provider disconnected"),
        result = timeout(crate::client::CALL_TIMEOUT, ready.changed()) => {
            result.context("hidden desktop provider sent no hello")??;
        }
    }
    let (stop, stopped) = oneshot::channel();
    let desktop = Desktop {
        registry: Arc::clone(&registry),
        display: display.to_owned(),
        number,
        socket: socket.to_owned(),
        _stop: stop,
    };
    shared.agents.started(id, changes, Ok(desktop));
    tokio::select! {
        _ = stopped => {}
        () = &mut link => shared.agents.ended(id,&registry),
    }
    Ok(())
}
