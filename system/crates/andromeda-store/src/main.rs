//! andromeda-store: finds, installs and removes apps for the store window and the launcher. Session bus,
//! `org.andromeda.Store1`, D-Bus activated; no root. Apps come from Flathub and are installed for the user;
//! the distribution's own packages and the Snap Store are a second and a third place for the same apps. A downloaded
//! `AppImage`, Debian package or Android app is installed and removed here too.

mod access;
mod android;
mod app_files;
mod appimages;
mod catalogue;
mod data;
mod debs;
mod flatpak;
mod offers;
mod opinions;
mod packages;
mod pictures;
mod queue;
mod service;
mod shelves;
mod snap;
mod stand_ins;
mod trials;
mod updates;
mod web;

use std::path::PathBuf;
use std::time::Duration;

use andromeda_rt::Shutdown;
use anyhow::{Context, Result};

const NAME: &str = "org.andromeda.Store1";
/// The catalogue takes some megabytes; it is read again in well under a second.
const IDLE_EXIT: Duration = Duration::from_secs(600);
const IDLE_CHECK: Duration = Duration::from_secs(60);

fn main() -> Result<()> {
    andromeda_rt::crash::init("andromeda-store");
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, serve)
}

async fn serve(shutdown: Shutdown) -> Result<()> {
    let home = std::env::var_os("HOME").map(PathBuf::from).filter(|p| p.is_absolute()).context("no HOME")?;
    let store = service::Store::new(home.join(".var/app"));
    store.finish_updates().await;
    store.load().await;
    let conn = zbus::connection::Builder::session().serve_at(service::PATH, store.clone()).name(NAME).build().await?;
    log::info!("serving {NAME}");
    tokio::spawn(service::Store::tidy_files());
    tokio::spawn({
        let (store, conn) = (store.clone(), conn.clone());
        async move { store.work(conn).await }
    });
    tokio::spawn({
        let (store, conn) = (store.clone(), conn.clone());
        async move { store.keep_fresh(&conn).await }
    });
    tokio::spawn({
        let (store, conn) = (store.clone(), conn.clone());
        async move { store.watch_trials(&conn).await }
    });
    let mut tick = tokio::time::interval(IDLE_CHECK);
    loop {
        tokio::select! {
            () = shutdown.cancelled() => {
                store.stop();
                return Ok(());
            }
            _ = tick.tick() => {
                if store.idle() >= IDLE_EXIT {
                    log::info!("idle; exiting");
                    return Ok(());
                }
            }
        }
    }
}
