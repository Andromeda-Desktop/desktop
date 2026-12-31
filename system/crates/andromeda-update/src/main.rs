//! andromeda-update: software update checks for the Settings page (docs/system.md §1, U1). Session bus,
//! `org.andromeda.Update1`, D-Bus activated; no root. Installs are the root helper's job (U2).

mod db_watch;
mod flatpak;
mod fwupd;
#[cfg(feature = "apt")]
#[path = "apt.rs"]
mod packages;
#[cfg(feature = "arch")]
#[path = "pacman.rs"]
mod packages;
mod service;
mod snap;

use std::path::PathBuf;

use anyhow::{Context, Result};
use futures_util::StreamExt;
use zbus::Connection;

const NAME: &str = "org.andromeda.Update1";

fn xdg(var: &str, fallback: &str) -> Result<PathBuf> {
    std::env::var_os(var)
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|home| PathBuf::from(home).join(fallback)))
        .context("no HOME")
}

fn main() -> Result<()> {
    andromeda_rt::crash::init("andromeda-update");
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, serve)
}

async fn serve(shutdown: andromeda_rt::Shutdown) -> Result<()> {
    let cache = xdg("XDG_CACHE_HOME", ".cache")?.join("andromeda/update");
    let state = xdg("XDG_STATE_HOME", ".local/state")?.join("andromeda/update");
    let channel_changes = async {
        let system = Connection::system().await?;
        service::helper_proxy(&system).await?.receive_signal("ChannelChanged").await
    }
    .await;
    let conn = zbus::connection::Builder::session()
        .serve_at(service::PATH, service::Update::new(cache, state))
        .name(NAME)
        .build()
        .await?;
    log::info!("serving {NAME}");
    match channel_changes {
        Ok(mut changes) => {
            let conn = conn.clone();
            tokio::spawn(async move {
                while changes.next().await.is_some() {
                    if let Ok(iface) = conn.object_server().interface::<_, service::Update>(service::PATH).await {
                        iface.get().await.refresh_channel(&conn, iface.signal_emitter()).await;
                    }
                }
            });
        }
        Err(e) => log::warn!("watch update channel: {e}"),
    }
    tokio::spawn(async move {
        if let Err(e) = db_watch::run(conn, packages::WATCH).await {
            log::warn!("package database watch: {e}");
        }
    });
    shutdown.cancelled().await;
    Ok(())
}
