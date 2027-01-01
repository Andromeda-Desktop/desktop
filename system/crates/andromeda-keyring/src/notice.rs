//! Questions to the user, as notices with buttons.

use std::collections::HashMap;

use andromeda_rt::logged::Logged as _;
use andromeda_rt::notify;
use futures_util::StreamExt as _;
use zbus::message::Type;
use zbus::{Connection, MatchRule, MessageStream};

use crate::bus::owned;

const APP: &str = "Passwords";
const ICON: &str = "andromeda-glyph:key";

async fn show(bus: &Connection, summary: &str, body: &str, actions: &[&str]) -> zbus::Result<u32> {
    let hints = HashMap::from([("category", "system".into())]);
    notify::notify(bus, &notify::Notice { app: APP, replaces: 0, icon: ICON, summary, body, actions, hints }).await
}

// Both wait for the shell: the session starts this program and the shell together.

pub async fn tell(bus: &Connection, summary: &str, body: &str) -> zbus::Result<()> {
    owned(bus, notify::NAME).await?;
    show(bus, summary, body, &[]).await.map(|_| ())
}

/// The key of the button the user pressed; `None` when the notice closed without one. `actions`: key, label pairs.
pub async fn ask(bus: &Connection, summary: &str, body: &str, actions: &[&str]) -> zbus::Result<Option<String>> {
    owned(bus, notify::NAME).await?;
    let rule = MatchRule::builder().msg_type(Type::Signal).sender(notify::NAME).interface(notify::NAME).build()?;
    // Before the notice, so no answer comes too early. A press comes before the close it causes.
    let mut signals = MessageStream::for_match_rule(rule, bus, None).await?;
    let notice = show(bus, summary, body, actions).await?;
    while let Some(message) = signals.next().await {
        let message = message?;
        match message.header().member().map(ToString::to_string).as_deref() {
            Some("ActionInvoked") => {
                let (id, key): (u32, String) = message.body().deserialize()?;
                if id == notice {
                    notify::close(bus, id).await.expected("close the answered notice");
                    return Ok(Some(key));
                }
            }
            Some("NotificationClosed") => {
                let (id, _): (u32, u32) = message.body().deserialize()?;
                if id == notice {
                    return Ok(None);
                }
            }
            _ => {}
        }
    }
    Ok(None)
}
