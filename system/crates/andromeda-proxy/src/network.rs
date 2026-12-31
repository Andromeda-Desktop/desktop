//! The connections that are up, by `NetworkManager` UUID: the primary one, and what lies under it when it is a VPN.

use std::sync::Arc;

use andromeda_rt::logged::Logged as _;
use futures_util::StreamExt as _;
use zbus::proxy::CacheProperties;
use zbus::{Connection, MatchRule, MessageStream, OwnedObjectPath};

use crate::hub::Hub;

const BUS: &str = "org.freedesktop.NetworkManager";
const PATH: &str = "/org/freedesktop/NetworkManager";
const ACTIVE: &str = "org.freedesktop.NetworkManager.Connection.Active";
/// The kinds a tunnel can run over.
const UNDER: [&str; 8] = ["802-3-ethernet", "802-11-wireless", "gsm", "cdma", "pppoe", "bluetooth", "vlan", "bond"];

async fn object<'a>(bus: &Connection, path: &'a str, interface: &'static str) -> zbus::Result<zbus::Proxy<'a>> {
    zbus::proxy::Builder::new(bus)
        .destination(BUS)
        .path(path)
        .interface(interface)
        .cache_properties(CacheProperties::No)
        .build()
        .await
}

async fn uuid(bus: &Connection, path: &OwnedObjectPath) -> zbus::Result<String> {
    object(bus, path.as_str(), ACTIVE).await?.get_property("Uuid").await
}

/// The primary connection first; empty without one.
async fn current(bus: &Connection) -> zbus::Result<Vec<String>> {
    let manager = object(bus, PATH, BUS).await?;
    let primary: OwnedObjectPath = manager.get_property("PrimaryConnection").await?;
    if primary.as_str() == "/" {
        return Ok(Vec::new());
    }
    let active = object(bus, primary.as_str(), ACTIVE).await?;
    let mut found = vec![active.get_property::<String>("Uuid").await?];
    if active.get_property("Vpn").await? {
        // A VPN plugin's connection names the one it was started over.
        let base: OwnedObjectPath = active.get_property("SpecificObject").await?;
        if base.as_str() != "/" {
            found.push(uuid(bus, &base).await?);
        }
    } else if matches!(active.get_property::<String>("Type").await?.as_str(), "wireguard" | "tun") {
        // A tunnel that is a device of its own names none: the physical connections that are up carry it.
        let all: Vec<OwnedObjectPath> = manager.get_property("ActiveConnections").await?;
        for path in all.iter().filter(|path| **path != primary) {
            let other = object(bus, path.as_str(), ACTIVE).await?;
            if UNDER.contains(&other.get_property::<String>("Type").await?.as_str()) {
                found.push(uuid(bus, path).await?);
            }
        }
    }
    Ok(found)
}

async fn read(bus: &Connection, hub: &Hub) {
    match current(bus).await {
        Ok(networks) => hub.set_networks(networks),
        Err(e) => {
            log::debug!("no network is named: {e}");
            hub.set_networks(Vec::new());
        }
    }
}

/// Tells the hub the network once, then on each change. Without `NetworkManager` no connection is named.
pub async fn watch(bus: Connection, hub: Arc<Hub>) -> zbus::Result<()> {
    let changes = MatchRule::builder()
        .msg_type(zbus::message::Type::Signal)
        .sender(BUS)
        .path(PATH)
        .interface("org.freedesktop.DBus.Properties")
        .build()?;
    let owners = MatchRule::builder()
        .msg_type(zbus::message::Type::Signal)
        .sender("org.freedesktop.DBus")
        .interface("org.freedesktop.DBus")
        .member("NameOwnerChanged")
        .arg(0, BUS)
        .build()?;
    // Listening before the first read, so no change falls between them.
    let mut events = futures_util::stream::select(
        MessageStream::for_match_rule(changes, &bus, None).await?,
        MessageStream::for_match_rule(owners, &bus, None).await?,
    );
    read(&bus, &hub).await;
    tokio::spawn(async move {
        while events.next().await.and_then(|event| event.logged("NetworkManager's signals")).is_some() {
            read(&bus, &hub).await;
        }
        log::warn!("the system bus closed; the network is no longer followed");
    });
    Ok(())
}
