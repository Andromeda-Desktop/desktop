//! andromeda-update-helper: root actions for Software Update (docs/system.md §1, U2). System bus,
//! `org.andromeda.UpdateHelper1`, D-Bus activated through systemd; exits after 5 idle minutes.

mod apps;
mod channel;
#[cfg(feature = "arch")]
mod databases;
#[cfg(feature = "arch")]
mod fetch;
mod guard;
mod helper;
mod migrations;
mod named;
mod snapshot;
#[cfg(feature = "apt")]
#[path = "transaction_apt.rs"]
mod transaction;
#[cfg(feature = "arch")]
mod transaction;

use std::time::Duration;

use anyhow::Result;

const NAME: &str = "org.andromeda.UpdateHelper1";
const IDLE_EXIT: Duration = Duration::from_secs(300);

fn main() -> Result<()> {
    andromeda_rt::crash::init("andromeda-update-helper");
    // systemd sets STATE_DIRECTORY from StateDirectory=.
    let state_dir: std::path::PathBuf =
        std::env::var_os("STATE_DIRECTORY").map_or_else(|| "/var/lib/andromeda-update".into(), Into::into);
    // The package's install script and pacman hook.
    let migrations_dir = std::path::Path::new(migrations::DIR);
    match std::env::args().nth(1).as_deref() {
        Some("--seed-migrations") => migrations::seed(migrations_dir, &state_dir, true),
        Some("--run-migrations") => migrations::run(migrations_dir, &state_dir, true).map(|_| ()),
        // andromeda-update-recover.service at boot. SIGTERM only cancels the token, which recover ignores: a stop
        // waits. At boot nobody is logged in, so there is no proxy relay to use.
        Some("--recover") => andromeda_rt::run(1, |_| async move {
            let questions = tokio::task::spawn_blocking(move || guard::recover(&state_dir, &[], None)).await??;
            anyhow::ensure!(questions.is_empty(), "the next update asks first: {}", questions.join("; "));
            Ok(())
        }),
        _ => andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| serve(shutdown, state_dir)),
    }
}

async fn serve(shutdown: andromeda_rt::Shutdown, state_dir: std::path::PathBuf) -> Result<()> {
    let helper = helper::Helper::new(state_dir);
    let _conn = zbus::connection::Builder::system()
        .serve_at(helper::PATH, helper.clone())
        .serve_at(apps::PATH, apps::Apps::new(helper.clone()))
        .name(NAME)
        .build()
        .await?;
    log::info!("serving {NAME}");
    // A stop (shutdown, package upgrade) waits for a running commit: KillMode=mixed leaves its children alone and
    // TimeoutStopSec covers the longest commit.
    let mut stopping = false;
    let mut tick = tokio::time::interval(Duration::from_secs(30));
    loop {
        tokio::select! {
            _ = tick.tick() => {}
            () = shutdown.cancelled(), if !stopping => {
                log::info!("stop requested: exits once no update runs");
                stopping = true;
            }
        }
        if helper.may_exit(stopping, IDLE_EXIT) {
            return Ok(());
        }
    }
}
