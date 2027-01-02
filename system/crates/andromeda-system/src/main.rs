//! andromeda-system: the desktop's one system API, `org.andromeda.System1` (docs/system-health.md). Runs on the
//! system bus; `DBUS_SYSTEM_BUS_ADDRESS` points it at a test bus.

mod battery;
mod before;
mod boot_report;
mod bus;
mod closed;
mod crashes;
mod diagnostics;
mod display;
mod drives;
mod eap_chain;
mod engine;
mod explain;
mod expr;
mod guard;
mod health_cards;
mod holds;
mod jobs;
mod kbd_backlight;
mod kernel_crash;
mod knobs;
mod login;
mod manager;
mod memory;
mod network;
mod nm;
mod nm_control;
mod orientation;
mod people;
mod plugs;
mod policy;
mod polkit;
mod power;
mod procs;
mod rules;
mod sensors;
mod session;
mod sleep;
mod sleep_cooldown;
mod sleep_report;
mod sleep_stall;
mod sleep_stats;
mod startup;
mod state;
mod storage;
mod store;
mod thermal;
mod units;
mod wake;
mod wifi;

use std::path::PathBuf;
use std::time::Duration;

use anyhow::Result;

pub const NAME: &str = "org.andromeda.System1";
/// `StateDirectory=` of the service.
const STATE: &str = "/var/lib/andromeda-system";
/// How long a stop waits for state writes. With the other waits of a stop it fits a `TimeoutStopSec` of 10 s.
const STOP_WRITES: Duration = Duration::from_secs(4);

fn main() -> Result<()> {
    if std::env::args().nth(1).as_deref() == Some("--sleep-hook") {
        // systemd-sleep: `pre|post`; SYSTEMD_SLEEP_ACTION names the phase (suspend-then-hibernate has two).
        let phase = std::env::args().nth(2).unwrap_or_default();
        let action = std::env::var("SYSTEMD_SLEEP_ACTION").unwrap_or_default();
        if phase == "pre" {
            let mode = std::fs::read_to_string("/sys/power/mem_sleep").ok().and_then(|s| sleep_stats::selected(&s));
            sleep_cooldown::pre(&action, mode.as_deref().unwrap_or_default());
        }
        return sleep_stats::hook(&phase, &action);
    }
    if std::env::args().nth(1).as_deref() == Some("--save-devcoredump") {
        let name = std::env::args().nth(2).unwrap_or_default();
        return crashes::save_and_free(&name, &PathBuf::from(STATE).join("crashes"));
    }
    let session = std::env::args().nth(1).as_deref() == Some("--session");
    andromeda_rt::crash::init(if session { "andromeda-system-session" } else { "andromeda-system" });
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| async move {
        let ended = if session {
            // It ends on `shutdown` itself, after the memory guard resumes a job it holds.
            Box::pin(session::run(shutdown)).await
        } else {
            serve(shutdown).await
        };
        if !store::finish(STOP_WRITES) {
            log::warn!("store: a write did not end within {STOP_WRITES:?}");
        }
        ended
    })
}

async fn serve(shutdown: andromeda_rt::Shutdown) -> Result<()> {
    // systemd sets STATE_DIRECTORY from StateDirectory=; tests point it at a temp dir.
    let state = std::env::var_os("STATE_DIRECTORY").map_or_else(|| STATE.into(), PathBuf::from);
    let policy = policy::new(state.join("explain.jsonl"), state.join("knobs.toml"), state.join("before-holds.toml"));
    plugs::init(state.join("plugs.jsonl"));
    sleep_stats::forget(&sleep_stats::phases_path());
    let (sleep_tx, sleep_rx) = tokio::sync::mpsc::unbounded_channel();
    let network = network::Network::new(state.join("hotspot-interfaces"));
    let eap_chains = network.eap_chains();
    let conn = zbus::connection::Builder::system()
        .serve_at(manager::PATH, zbus::fdo::ObjectManager)
        .serve_at(manager::PATH, manager::Manager::default())
        .serve_at(power::PATH, power::Power::default())
        .serve_at(memory::PATH, memory::Memory::default())
        .serve_at(network::PATH, network)
        .serve_at(login::PATH, login::Login { sleep: sleep_tx, wakes: wake::Wakes::default() })
        .serve_at(people::PATH, people::People::new(&state))
        .serve_at(storage::PATH, storage::Storage::default())
        .serve_at(storage::PATH, drives::Drives)
        .serve_at(thermal::PATH, thermal::Thermal::default())
        .serve_at(display::PATH, display::Display::default())
        .serve_at(diagnostics::PATH, diagnostics::Diagnostics::default())
        .serve_at(sensors::PATH, sensors::Sensors::default())
        .serve_at(knobs::PATH, knobs::Knobs { policy: policy.clone() })
        .serve_at(explain::PATH, explain::Explain { policy: policy.clone() })
        .name(NAME)
        .build()
        .await?;
    match memory::serve_low_memory_monitor(&conn).await {
        Ok(true) => log::info!("serving {} for GLib memory monitors", memory::LMM_NAME),
        Ok(false) => {}
        Err(e) => log::warn!("{}: {e}", memory::LMM_NAME),
    }
    tokio::spawn(knobs::release_on_exit(conn.clone(), policy.clone()));
    tokio::spawn(power::run(conn.clone(), policy.clone()));
    tokio::spawn(battery::run(conn.clone(), policy));
    tokio::spawn(kbd_backlight::run(conn.clone()));
    tokio::spawn(power::sample_rapl(conn.clone()));
    tokio::spawn(memory::run(conn.clone()));
    tokio::spawn(network::run(conn.clone()));
    tokio::spawn(eap_chain::run(conn.clone(), eap_chains));
    // Read before report_unfinished removes it.
    let asleep = tokio::fs::read_to_string(state.join(sleep_report::NOTE)).await.unwrap_or_default();
    let boot = tokio::spawn(boot_report::begin(state.clone(), asleep));
    tokio::spawn(sleep_report::report_unfinished(conn.clone(), state.clone()));
    tokio::spawn(login::run(conn.clone(), sleep_rx, state.clone()));
    tokio::spawn(people::run(conn.clone()));
    tokio::spawn(storage::run(conn.clone()));
    tokio::spawn(thermal::run(conn.clone()));
    tokio::spawn(sensors::run(conn.clone()));
    tokio::spawn(sensors::run_orientation(conn.clone()));
    let store = state.join("crashes");
    tokio::task::spawn_blocking(move || crashes::save_left_devcoredumps(&store));
    let _ = sd_notify::notify(&[sd_notify::NotifyState::Ready]);
    if let Some(timeout) = sd_notify::watchdog_enabled() {
        // The ping runs on the same single-threaded loop as every backend, so a stuck loop misses it.
        tokio::spawn(async move {
            let mut tick = tokio::time::interval(timeout / 2);
            loop {
                tick.tick().await;
                let _ = sd_notify::notify(&[sd_notify::NotifyState::Watchdog]);
            }
        });
    }
    log::info!("serving {NAME}");
    shutdown.cancelled().await;
    if tokio::time::timeout(andromeda_rt::DRAIN, boot).await.is_err() {
        log::warn!("boot: the report of the last boot did not end in time");
    }
    boot_report::end(&state).await;
    Ok(())
}
