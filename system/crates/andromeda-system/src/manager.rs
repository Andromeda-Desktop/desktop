//! `/org/andromeda/System1`: API version and which areas are available, with the reason when one is not.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::sync::LazyLock;

use crate::bus::OwnerWatch;
use tokio::sync::watch;
use zbus::message::Header;
use zbus::{Connection, interface};

pub const PATH: &str = "/org/andromeda/System1";
pub const VERSION: u32 = 1;

/// Areas some client watches; expensive fields (RAPL energy, 1 s samples) run only while their area is in it.
static WATCHED: LazyLock<watch::Sender<BTreeSet<String>>> = LazyLock::new(|| watch::Sender::new(BTreeSet::new()));

pub fn watched() -> watch::Receiver<BTreeSet<String>> {
    WATCHED.subscribe()
}

#[derive(Default)]
pub struct Manager {
    areas: BTreeMap<String, (bool, String)>,
    /// watch id -> (caller's unique name, areas)
    watches: HashMap<u32, (String, Vec<String>)>,
    owners: HashMap<String, OwnerWatch>,
    next_watch: u32,
}

impl Manager {
    fn publish_watched(&self) {
        let areas: BTreeSet<String> = self.watches.values().flat_map(|(_, areas)| areas.iter().cloned()).collect();
        WATCHED.send_if_modified(|current| std::mem::replace(current, areas.clone()) != areas);
    }
}

#[interface(name = "org.andromeda.System1.Manager")]
impl Manager {
    #[zbus(property(emits_changed_signal = "const"))]
    #[allow(clippy::unused_self)]
    fn version(&self) -> u32 {
        VERSION
    }

    /// area -> (available, reason); the reason names the backend and why, so Settings never shows a blank value.
    #[zbus(property)]
    fn areas(&self) -> BTreeMap<String, (bool, String)> {
        self.areas.clone()
    }

    /// Starts the expensive sampling of these areas (1 s) until `Unwatch` or until the caller leaves the bus.
    #[allow(clippy::needless_pass_by_value)] // zbus hands the header by value
    fn watch(
        &mut self,
        areas: Vec<String>,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> zbus::fdo::Result<u32> {
        let owner = header.sender().ok_or_else(|| zbus::fdo::Error::Failed("no sender".into()))?.to_string();
        self.next_watch = self.next_watch.wrapping_add(1);
        let id = self.next_watch;
        self.watches.insert(id, (owner.clone(), areas));
        self.publish_watched();
        self.owners.entry(owner.clone()).or_insert_with(|| {
            let conn = conn.clone();
            OwnerWatch::spawn(async move {
                if crate::bus::vanished(&conn, &owner).await.is_ok()
                    && let Ok(iface) = conn.object_server().interface::<_, Manager>(PATH).await
                {
                    let mut manager = iface.get_mut().await;
                    manager.watches.retain(|_, (o, _)| *o != owner);
                    manager.owners.remove(&owner);
                    manager.publish_watched();
                }
            })
        });
        Ok(id)
    }

    /// Ends one of the caller's watches; another caller's id is ignored.
    #[allow(clippy::needless_pass_by_value)] // zbus hands the header by value
    fn unwatch(&mut self, id: u32, #[zbus(header)] header: Header<'_>) {
        let Some(sender) = header.sender() else { return };
        if self.watches.get(&id).is_some_and(|(owner, _)| owner == sender.as_str()) {
            self.watches.remove(&id);
            if !self.watches.values().any(|(owner, _)| owner == sender.as_str()) {
                self.owners.remove(sender.as_str());
            }
            self.publish_watched();
        }
    }
}

/// Records an area's availability and emits the change only when it differs.
pub async fn set_area(conn: &Connection, area: &str, available: bool, reason: &str) -> zbus::Result<()> {
    let iface = conn.object_server().interface::<_, Manager>(PATH).await?;
    let changed = {
        let mut manager = iface.get_mut().await;
        let next = (available, reason.to_owned());
        manager.areas.insert(area.to_owned(), next.clone()) != Some(next)
    };
    if changed {
        iface.get().await.areas_changed(iface.signal_emitter()).await?;
    }
    Ok(())
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;
    use std::time::Duration;
    use zbus::connection::{Builder, socket::Channel};

    struct Peer;
    #[zbus::interface(name = "org.freedesktop.DBus")]
    impl Peer {
        #[allow(clippy::unused_self, clippy::needless_pass_by_value)]
        fn name_has_owner(&self, name: String) -> bool {
            name == ":1.24"
        }
    }

    #[tokio::test(flavor = "current_thread")]
    async fn unwatch_releases_owner_listener_before_disconnect() {
        let (a, b) = Channel::pair();
        let guid = zbus::Guid::generate();
        let _peer = Builder::authenticated_socket(a, guid.clone())
            .p2p()
            .serve_at("/org/freedesktop/DBus", Peer)
            .build()
            .await
            .unwrap();
        let conn =
            Builder::authenticated_socket(b, guid).p2p().serve_at(PATH, Manager::default()).build().await.unwrap();
        let iface = conn.object_server().interface::<_, Manager>(PATH).await.unwrap();
        let msg = |owner| zbus::Message::method_call(PATH, "Watch").sender(owner).build(&()).unwrap();
        let owner = msg(":1.24");
        let other = msg(":1.25");
        let metrics = tokio::runtime::Handle::current().metrics();
        let baseline = metrics.num_alive_tasks();
        for _ in 0..128 {
            let mut obj = iface.get_mut().await;
            let power = obj.watch(vec!["power".into()], owner.header(), &conn).unwrap();
            let memory = obj.watch(vec!["memory".into()], owner.header(), &conn).unwrap();
            obj.unwatch(power, other.header());
            assert_eq!(obj.watches.len(), 2);
            obj.unwatch(power, owner.header());
            assert!(obj.watches.contains_key(&memory));
            drop(obj);
            tokio::task::yield_now().await;
            iface.get_mut().await.unwatch(memory, owner.header());
        }
        // A caller gone before the owner check must still lose all of its watches.
        iface.get_mut().await.watch(vec!["memory".into()], other.header(), &conn).unwrap();
        tokio::time::timeout(Duration::from_secs(2), async {
            while !iface.get().await.watches.is_empty() || metrics.num_alive_tasks() > baseline {
                tokio::task::yield_now().await;
            }
        })
        .await
        .unwrap();
    }
}
