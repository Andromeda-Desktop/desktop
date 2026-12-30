mod accessibility;
mod frame;
mod picture;

use std::path::Path;
use std::sync::{Arc, LazyLock};

use anyhow::ensure;
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value, json};
use tokio::sync::Semaphore;
use tokio::task::spawn_blocking;

use crate::client;
use crate::idl::ActionEntry;
use crate::proto::{Code, err};
use crate::registry::{LinkId, Shared};
pub use frame::History;

pub const NAME: &str = "window.look";
pub const CHANGES: &str = "window.changes";
pub const CAPTURE: &str = "window.capture";

pub static ENTRY: LazyLock<ActionEntry> = LazyLock::new(|| {
    ActionEntry::parse(json!({
        "name": NAME, "description": "Read changed window regions as text or pictures. Pass rev as since to follow.",
        "permission": "read", "reversible": true, "sensitive": false, "events": [], "result": "WindowLook",
        "args": [
            {"name":"id","type":"id","required":true,"example":"w1","description":"Window id"},
            {"name":"since","type":"i64","required":false,"description":"Previous revision"},
            {"name":"wait_ms","type":"u32","required":false,"description":"Wait up to 8000 ms for a quiet change"},
            {"name":"picture","type":"string","required":false,"description":"auto (default), never or always"},
            {"name":"max_pixels","type":"u32","required":false,"description":"Total picture budget, 1024 to 4000000 (default 800000)"}
        ]
    })).unwrap_or_else(|e| panic!("bad window.look entry: {e}"))
});

#[derive(Clone, Copy, Deserialize, Default)]
#[serde(rename_all = "lowercase")]
enum Picture {
    #[default]
    Auto,
    Never,
    Always,
}

#[derive(Deserialize)]
struct Request {
    id: String,
    since: Option<i64>,
    wait_ms: Option<u32>,
    #[serde(default)]
    picture: Picture,
    max_pixels: Option<u32>,
}

#[derive(Clone, Copy, Deserialize, Serialize, PartialEq, Eq, Hash)]
struct Rect {
    x: i64,
    y: i64,
    width: u32,
    height: u32,
}

impl Rect {
    fn right(self) -> i64 {
        self.x + i64::from(self.width)
    }
    fn bottom(self) -> i64 {
        self.y + i64::from(self.height)
    }

    fn intersects(self, other: Self) -> bool {
        self.x < other.right() && other.x < self.right() && self.y < other.bottom() && other.y < self.bottom()
    }

    fn valid(self) -> bool {
        self.x.unsigned_abs() <= 16384
            && self.y.unsigned_abs() <= 16384
            && (1..=16384).contains(&self.width)
            && (1..=16384).contains(&self.height)
    }
}

#[derive(Deserialize)]
struct Popup {
    #[serde(flatten)]
    rect: Rect,
    changed: bool,
}

#[derive(Deserialize)]
pub(crate) struct Changes {
    rev: i64,
    width: u32,
    height: u32,
    whole: bool,
    areas: Vec<Rect>,
    popups: Vec<Popup>,
    quiet_ms: u32,
}

impl Changes {
    fn content(&self) -> Rect {
        Rect { x: 0, y: 0, width: self.width, height: self.height }
    }

    fn validate(&self) -> anyhow::Result<()> {
        ensure!(self.content().valid() && self.areas.len() <= 8, "invalid window or area count");
        ensure!(self.areas.iter().all(|a| a.valid() && a.x >= 0 && a.y >= 0), "invalid damage area");
        ensure!(self.popups.iter().all(|p| p.rect.valid()), "invalid popup");
        Ok(())
    }

    fn reply(&self, parts: &[Part], pixels: u32) -> Value {
        let value = json!({"rev": self.rev, "width": self.width, "height": self.height, "whole": self.whole,
                           "quiet_ms": self.quiet_ms, "parts": parts, "pixels": pixels});
        let mut reply = crate::proto::ok(value);
        reply["changed"] = json!({});
        reply
    }
}

#[derive(Serialize)]
struct Part {
    #[serde(flatten)]
    rect: Rect,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    popup: bool,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    text: Vec<String>,
    #[serde(skip)]
    needs_picture: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    png: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    scale: Option<f64>,
}

impl Part {
    fn new(rect: Rect, popup: bool) -> Self {
        Self { rect, popup, text: Vec::new(), needs_picture: false, png: None, scale: None }
    }
}

fn unavailable(e: impl std::fmt::Display) -> Value {
    err(Code::Unavailable, &format!("{NAME}: {e}"), "retry window.look", &ENTRY.example())
}

pub(crate) async fn query(
    shared: &Shared,
    link: &LinkId,
    action: &str,
    args: &Map<String, Value>,
) -> Result<Value, Value> {
    let mut reply = client::invoke(shared, action, shared.call(link, action, args)?).await;
    if reply["ok"] != true {
        if reply["error"]["code"] == "not_found"
            && reply["error"]["hint"].as_str().is_none_or(str::is_empty)
            && let Some(id) = args.get("id").and_then(Value::as_str)
            && let Some(hint) = shared.window_hint(link, id)
        {
            reply["error"]["hint"] = hint.into();
        }
        return Err(reply);
    }
    Ok(reply["value"].take())
}

pub type Preview = Result<Option<(i64, Vec<u8>)>, Value>;

pub async fn preview(
    shared: Arc<Shared>,
    id: String,
    dir: std::path::PathBuf,
    budget: u32,
    since: Option<i64>,
) -> Preview {
    let (link, gate) = shared.preview(&id).ok_or_else(|| unavailable("no capture provider"))?;
    let mut args = Map::from_iter([("id".into(), Value::String(id))]);
    if let Some(rev) = since {
        args.insert("since".into(), rev.into());
        args.insert("wait_ms".into(), 8000.into());
    }
    let changes: Changes = serde_json::from_value(query(&shared, &link, CHANGES, &args).await?).map_err(unavailable)?;
    changes.validate().map_err(unavailable)?;
    if since == Some(changes.rev) {
        return Ok(None);
    }
    args.remove("since");
    args.remove("wait_ms");
    let capture = gate.acquire_owned().await.map_err(unavailable)?;
    // A capture already sent must consume its file even if the shell stops watching.
    tokio::spawn(async move {
        let _capture = capture;
        let value = query(&shared, &link, CAPTURE, &args).await?;
        spawn_blocking(move || {
            let frame = frame::Frame::open(&dir, value)?;
            anyhow::Ok(Some((frame.changes.rev, frame.preview(budget)?)))
        })
        .await
        .map_err(unavailable)?
        .map_err(unavailable)
    })
    .await
    .map_err(unavailable)?
}

/// The request of a look with its pixel budget, or why it is no request.
fn parse(args: &Map<String, Value>) -> Result<(Request, u32), Value> {
    let invalid = |reason: &str| err(Code::InvalidArgument, reason, "see window.look in help", &ENTRY.example());
    let request: Request = serde_json::from_value(Value::Object(args.clone())).map_err(|e| invalid(&e.to_string()))?;
    let budget = request.max_pixels.unwrap_or(800_000);
    if !(1024..=4_000_000).contains(&budget) {
        return Err(invalid("max_pixels must be between 1024 and 4000000"));
    }
    if request.wait_ms.is_some_and(|ms| ms > 8000) {
        return Err(invalid("wait_ms must be at most 8000"));
    }
    Ok((request, budget))
}

pub fn check(args: &Map<String, Value>) -> Result<(), Value> {
    parse(args).map(|_| ())
}

pub async fn run(
    shared: &Shared,
    link: LinkId,
    gate: Arc<Semaphore>,
    dir: &Path,
    args: &Map<String, Value>,
    grant: Option<&crate::agents::Grant>,
) -> Result<Value, Value> {
    let (request, budget) = parse(args)?;
    let mut forwarded = args.clone();
    forwarded.remove("picture");
    forwarded.remove("max_pixels");
    let changes: Changes =
        serde_json::from_value(query(shared, &link, CHANGES, &forwarded).await?).map_err(unavailable)?;
    changes.validate().map_err(unavailable)?;
    shared.looked(&request.id, changes.rev);
    if changes.areas.is_empty() && !changes.popups.iter().any(|p| p.changed) {
        shared.history(&link, &request.id, Some(&changes));
        return Ok(changes.reply(&[], 0));
    }

    let _capture = gate.acquire().await.map_err(unavailable)?;
    if grant.is_some_and(|g| g.changes.has_changed().unwrap_or(true)) {
        return Err(unavailable("desktop access changed"));
    }
    forwarded.remove("wait_ms");
    let value = query(shared, &link, CAPTURE, &forwarded).await?;
    let previous = shared.history(&link, &request.id, None);
    let dir = dir.to_owned();
    let kept = grant.map(|g| (Arc::clone(&g.record), request.id.clone()));
    let (frame, history, mut parts) = spawn_blocking(move || {
        let frame = frame::Frame::open(&dir, value)?;
        if let Some((record, window)) = kept {
            record.seen(&window, frame.preview(crate::history::PICTURE)?);
        }
        let (history, parts) = frame.filter(previous.as_deref(), request.since)?;
        anyhow::Ok((frame, history, parts))
    })
    .await
    .map_err(unavailable)?
    .map_err(unavailable)?;
    shared.remember(&link, &request.id, history);
    if parts.is_empty() {
        return Ok(frame.changes.reply(&[], 0));
    }
    accessibility::read(frame.pid, &frame.title, &mut parts).await;
    spawn_blocking(move || {
        let pixels = frame.draw(&mut parts, request.picture, budget)?;
        anyhow::Ok(frame.changes.reply(&parts, pixels))
    })
    .await
    .map_err(unavailable)?
    .map_err(unavailable)
}
