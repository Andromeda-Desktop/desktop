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
mod fdroid;
mod flatpak;
mod offers;
mod opinions;
mod packages;
mod pictures;
mod places;
mod queue;
mod service;
mod shelves;
mod snap;
mod stand_ins;
mod trials;
mod updates;
mod web;

use std::os::unix::process::CommandExt as _;
use std::path::PathBuf;
use std::process::Command;
use std::time::Duration;

use andromeda_rt::Shutdown;
use andromeda_rt::proxy::Relay;
use anyhow::{Context, Result};

const NAME: &str = "org.andromeda.Store1";
/// The catalogue takes some megabytes; it is read again in well under a second.
const IDLE_EXIT: Duration = Duration::from_secs(600);
const IDLE_CHECK: Duration = Duration::from_secs(60);
const RELAY_CHECK: Duration = Duration::from_secs(2);

fn main() -> Result<()> {
    andromeda_rt::crash::init("andromeda-store");
    let relay = Relay::own();
    if let Some(relay) = &relay {
        take_up(relay)?;
    }
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| serve(shutdown, relay))
}

/// libflatpak downloads with libcurl, which reads only this process's environment. So a store that lacks the relay's
/// variables starts itself again with them.
fn take_up(relay: &Relay) -> Result<()> {
    let variables = relay.variables();
    if variables.iter().all(|(name, value)| std::env::var(name).is_ok_and(|set| set == *value)) {
        return Ok(());
    }
    let program = std::env::current_exe().context("no program to start again")?;
    let failed = Command::new(program).args(std::env::args_os().skip(1)).envs(variables).exec();
    Err(failed).context("start again with the proxy relay")
}

/// `started`: the relay of this process's environment. When another one appears, the store exits once it is quiet, and
/// the next call starts it with that one.
async fn serve(shutdown: Shutdown, started: Option<Relay>) -> Result<()> {
    let home = std::env::var_os("HOME").map(PathBuf::from).filter(|p| p.is_absolute()).context("no HOME")?;
    let store = service::Store::new(home.join(".var/app"));
    store.finish_updates().await;
    tokio::join!(store.load(), store.load_fdroid());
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
    let mut relay_tick = tokio::time::interval(RELAY_CHECK);
    loop {
        tokio::select! {
            _ = relay_tick.tick() => {
                let now = Relay::own();
                if now.is_some() && now != started && store.quiet() {
                    log::info!("a proxy relay appeared; exiting to take it up");
                    return Ok(());
                }
            }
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
