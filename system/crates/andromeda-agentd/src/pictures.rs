use std::io::Write;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use futures_util::future::BoxFuture;
use serde_json::{Value, json};
use tokio::sync::watch;
use tokio::time::{Instant, sleep_until};

use crate::agents::Agents;
use crate::look;
use crate::proto::{Code, err, ok};
use crate::registry::Shared;

pub struct Pictures {
    agent: String,
    budget: u32,
    registry: Arc<Shared>,
    updates: watch::Receiver<u64>,
    window: Option<String>,
    since: Option<i64>,
    due: Instant,
    pending: Option<BoxFuture<'static, look::Preview>>,
    file: Option<tempfile::TempPath>,
}

impl Pictures {
    pub fn request(slot: &mut Option<Self>, shared: &Arc<Shared>, request: &Value) -> Value {
        if request.get("agent") == Some(&Value::Null) {
            *slot = None;
            return ok(Value::Null);
        }
        let Some(agent) = request["agent"].as_str() else {
            return err(Code::InvalidArgument, "pictures needs an agent", "", "");
        };
        let Some(budget) =
            request["max_pixels"].as_u64().and_then(|v| u32::try_from(v).ok()).filter(|v| (1..=4_000_000).contains(v))
        else {
            return err(Code::InvalidArgument, "invalid picture budget", "", "");
        };
        let Some((registry, window)) = Agents::view_target(shared, agent) else {
            return err(Code::Conflict, "agent has no desktop", "", "");
        };
        let due = slot.as_ref().map_or_else(Instant::now, |p| p.due);
        *slot = Some(Self {
            agent: agent.to_owned(),
            budget,
            updates: registry.subscribe(),
            registry,
            window,
            since: None,
            due,
            pending: None,
            file: None,
        });
        ok(Value::Null)
    }

    pub fn refresh(slot: &mut Option<Self>, shared: &Arc<Shared>) {
        let Some(view) = slot else { return };
        let Some((registry, window)) = Agents::view_target(shared, &view.agent) else {
            *slot = None;
            return;
        };
        if !Arc::ptr_eq(&view.registry, &registry) || window != view.window {
            view.updates = registry.subscribe();
            view.registry = registry;
            view.window = window;
            view.since = None;
            view.pending = None;
            view.file = None;
        }
    }

    pub async fn next(slot: &mut Option<Self>, shared: &Arc<Shared>, dir: &Path) -> Value {
        loop {
            let Some(view) = slot else { return std::future::pending().await };
            if view.pending.is_none()
                && let Some(window) = &view.window
            {
                let job =
                    look::preview(Arc::clone(&view.registry), window.clone(), dir.to_owned(), view.budget, view.since);
                let due = view.due;
                view.pending = Some(Box::pin(async move {
                    sleep_until(due).await;
                    job.await
                }));
            }
            let result = tokio::select! {
                biased;
                _ = view.updates.changed() => {
                    Self::refresh(slot, shared);
                    continue;
                },
                result = async {
                    match &mut view.pending {
                        Some(job) => job.await,
                        None => std::future::pending().await,
                    }
                } => result,
            };
            view.pending = None;
            view.due = Instant::now() + Duration::from_secs(1);
            match result {
                Ok(Some((rev, png))) => {
                    view.file = None;
                    match write_png(dir, &png) {
                        Ok(file) => {
                            let line = json!({"picture":file.to_path_buf()});
                            view.file = Some(file);
                            view.since = Some(rev);
                            return line;
                        }
                        Err(e) => log::warn!("writing agent picture: {e}"),
                    }
                }
                Ok(None) => {}
                Err(e) => log::debug!("watching agent: {e}"),
            }
        }
    }
}

fn write_png(dir: &Path, bytes: &[u8]) -> std::io::Result<tempfile::TempPath> {
    let mut file = tempfile::Builder::new().prefix("andromeda-agent-view-").suffix(".png").tempfile_in(dir)?;
    file.write_all(bytes)?;
    Ok(file.into_temp_path())
}
