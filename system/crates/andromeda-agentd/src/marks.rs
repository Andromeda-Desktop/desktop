//! Tells the compositor which windows agents may use, so that the user sees it on the windows.

use std::sync::Arc;

use serde_json::{Map, Value, json};
use tokio::time::{Instant, sleep_until};

use crate::client;
use crate::registry::{LinkId, Shared};

const MARKS: &str = "window.marks";

/// Sends the whole list each time it changes, and again to a compositor that connects anew.
pub async fn run(shared: &Arc<Shared>) {
    let mut access = shared.agents.shared_windows();
    let mut registry = shared.subscribe();
    let mut sent: Option<(LinkId, Value)> = None;
    loop {
        access.borrow_and_update();
        registry.borrow_and_update();
        let (list, quiet) = shared.agents.marks(shared);
        if let Some(link) = shared.offering(MARKS) {
            // A compositor that connects anew has no marks.
            let shown = sent.take().filter(|(to, _)| *to == link).map_or_else(|| json!([]), |(_, shown)| shown);
            if shown == list {
                sent = Some((link, shown));
            } else {
                let args = Map::from_iter([("agents".to_owned(), list.clone())]);
                if let Ok(call) = shared.call(&link, MARKS, &args) {
                    let reply = client::invoke(shared, MARKS, call).await;
                    if reply["ok"] != true {
                        log::warn!("marking the shared windows: {}", reply["error"]["message"]);
                    }
                }
                sent = Some((link, list));
            }
        } else {
            sent = None;
        }
        tokio::select! {
            _ = access.changed() => {}
            _ = registry.changed() => {}
            () = async {
                match quiet {
                    Some(at) => sleep_until(Instant::from_std(at)).await,
                    None => std::future::pending().await,
                }
            } => {}
        }
    }
}
