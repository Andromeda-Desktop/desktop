//! `andromeda-system --session` (docs/system-health.md §1): runs the session-scope rules for one user. It reads the
//! state from the system part, places each episode's holds there (`Knobs.Hold`), alerts through
//! org.freedesktop.Notifications, and serves the merged explain log on the session bus.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::{Context, Result};
use futures_util::StreamExt;
use tokio::sync::{Mutex, Notify};
use zbus::object_server::SignalEmitter;
use zbus::{Connection, MatchRule, MessageStream, OwnedVariant, Variant, interface};

use crate::bus::{self, Remote};
use crate::engine::{Changes, Engine};
use crate::explain::{self, Entry, Log};
use crate::expr::{Value, Values};
use crate::holds::{Knob, KnobValue, Merge};
use crate::policy::now_ms;
use crate::rules::RuleValues;
use crate::rules::{self, Alert, Scope};
use crate::state::{AppRow, AppValues, Fields, InstanceRow, InstanceValues, Snapshot};
use crate::{NAME, crashes, knobs, memory, network, nm, power, procs, startup, storage, thermal, units};
use andromeda_rt::logged::Logged;
use andromeda_rt::notify;

const BATTERY: &str = "/org/andromeda/System1/Battery/DisplayDevice";
const RULES: &str = "/org/andromeda/System1/Rules";
/// Knobs the system part owns; the session part holds them with `Knobs.Hold`. The others it applies itself.
/// How often the clock fields (`battery.unplug_in_min`) are read again while one matters (on AC only).
const CLOCK_STEP: Duration = Duration::from_secs(5 * 60);
const SYSTEM_KNOBS: [&str; 3] = ["power.profile", "battery.charge_limit", "network.wifi_power_save"];
/// A synthetic state field: a session rule holds the profile, so the profile shown is not the user's pick.
const PROFILE_BY_RULE: &str = "power.profile_by_rule";
const COMPOSITOR: &str = "org.andromeda.Compositor1";
const APPS_PATH: &str = "/org/andromeda/Compositor1/Apps";
const APPS: &str = "org.andromeda.Compositor1.Apps";
/// `List()` keeps the compositor sampling for 2 min; asking every minute keeps it on while a per-app rule is on.
const APPS_EVERY: std::time::Duration = std::time::Duration::from_secs(60);
/// Process samples: each minute while the session is idle (wake rates), else each 5 min (memory growth).
const PROCS_IDLE_EVERY: Duration = Duration::from_secs(60);
const PROCS_EVERY_TICKS: u32 = 5;
const UNITS_EVERY: Duration = Duration::from_secs(2 * 60);
/// How often crash counts are read again, so a crash leaves `crash.count` 24 h after it.
const CRASHES_EVERY: Duration = Duration::from_secs(10 * 60);
/// The instance kinds the session part feeds besides `app`.
const KINDS: [&str; 3] = ["process", "crash", "unit"];

/// Alert strings until the i18n catalog reaches this process: key -> (summary, body).
fn alert_text(key: &str) -> (&'static str, &'static str) {
    match key {
        "low_power_plan" => {
            ("Low Power Mode is on", "The battery is low. The desktop uses less power until you plug in.")
        }
        "battery_critical" => ("Battery critically low", "Plug in now. The computer will soon shut down."),
        "drainer" => ("{app} uses a lot of energy", "It used {cpu} % of a CPU core for 2 minutes."),
        "thermal_hot" => {
            ("The computer is hot", "It runs slower to cool down. Background apps use less power until it cools.")
        }
        "fs_errors" => (
            "The file system on {fsmount} has errors",
            "Back up your files soon. A check at the next start can repair it.",
        ),
        "drive_failing" => ("A disk is failing", "Back up your files now. {drive} reports a hardware fault."),
        "leaving_home" => (
            "Saving power on the go",
            "You use a metered network on battery. Low Power Mode is on until you plug in or change networks.",
        ),
        "captive_portal" => ("Sign in to the network", "This network asks you to sign in before it lets you online."),
        "storage_low" => {
            ("Storage is almost full", "{free} GB free on {mount}. App caches use {cache} and the Trash uses {trash}.")
        }
        "wakeups" => ("{name} keeps the computer awake", "It woke the CPU {proc.wakeups_s} times a second while idle."),
        "background_cpu" => (
            "{name} uses the CPU in the background",
            "It uses {proc.cpu_pct} % of one core and shows no window. It drains the battery.",
        ),
        "memory_leak" => (
            "{name} uses more memory over time",
            "It grew {proc.growth_mb_h} MB an hour and uses {proc.anon_mb} MB now.",
        ),
        "crashed" => ("{name} crashed", "Crashes in the last day: {crash.count}. The system saved a crash report."),
        "unit_failed" => ("{name} failed", "This service stopped with an error. The system may not work as expected."),
        "slow_boot" => (
            "The computer starts slower",
            "It took {startup.boot_s} s to start. It usually takes {startup.boot_median_s} s.",
        ),
        "slow_login" => {
            ("Login is slower", "It took {startup.login_s} s to log in. It usually takes {startup.login_median_s} s.")
        }
        "sleep_shallow" => (
            "Sleep used more battery than it should",
            "The computer reached its deepest sleep for only {sleep.hw_sleep_pct} % of the last sleep. A device or a \
             driver kept it awake.",
        ),
        "battery_worn" => {
            ("The battery is worn", "It holds {battery.health_pct} % of its design capacity. Consider a replacement.")
        }
        _ => ("The desktop changed a setting", "Open Settings > Battery and Power to see why."),
    }
}

/// Bytes of the user's app caches and Trash, for the low storage alert; read once per alert, off the event loop.
async fn cleanup_sizes() -> (u64, u64) {
    let home = std::env::var_os("HOME").map(PathBuf::from).unwrap_or_default();
    let cache = std::env::var_os("XDG_CACHE_HOME").map_or_else(|| home.join(".cache"), PathBuf::from);
    let data = std::env::var_os("XDG_DATA_HOME").map_or_else(|| home.join(".local/share"), PathBuf::from);
    tokio::task::spawn_blocking(move || (dir_size(&cache), dir_size(&data.join("Trash")))).await.unwrap_or((0, 0))
}

/// Bytes of the regular files under `path`; symlinks are not followed.
fn dir_size(path: &std::path::Path) -> u64 {
    let Ok(entries) = std::fs::read_dir(path) else { return 0 };
    entries
        .filter_map(Result::ok)
        .map(|e| match e.metadata() {
            Ok(m) if m.is_dir() => dir_size(&e.path()),
            Ok(m) if m.is_file() => m.len(),
            _ => 0,
        })
        .sum()
}

/// `1.2 GB`, `340 MB`.
fn human_bytes(bytes: u64) -> String {
    #[allow(clippy::cast_precision_loss)] // shown to one decimal
    let b = bytes as f64;
    if b >= 1e9 { format!("{:.1} GB", b / 1e9) } else { format!("{:.0} MB", b / 1e6) }
}

/// Opens Activity on one app, as its alert's Open action asks.
/// Opens NetworkManager's check URL in the browser: the portal redirects it to its sign-in page.
async fn open_portal(system: &Connection) {
    let uri = match nm::connectivity_check_uri(system).await {
        Ok(uri) if !uri.is_empty() => uri,
        Ok(_) => return,
        Err(e) => {
            log::warn!("session: no connectivity check URL: {e:#}");
            return;
        }
    };
    match tokio::process::Command::new("xdg-open").arg(&uri).spawn() {
        Ok(mut child) => {
            tokio::spawn(async move { child.wait().await });
        }
        Err(e) => log::warn!("session: could not open {uri}: {e}"),
    }
}

/// A readable name from a `process`, `crash` or `unit` instance: `foot 812` -> `foot`, `/usr/bin/foot` -> `foot`,
/// `user plocate-updatedb.service` -> `plocate-updatedb`.
fn instance_name(instance: &str) -> String {
    let name = instance.strip_prefix("user ").unwrap_or(instance);
    let name =
        name.rsplit_once(' ').filter(|(_, pid)| pid.chars().all(|c| c.is_ascii_digit())).map_or(name, |(n, _)| n);
    let name = name.rsplit('/').next().unwrap_or(name);
    name.strip_suffix(".service").unwrap_or(name).to_owned()
}

fn open_activity(unit: &str) {
    match tokio::process::Command::new("andromeda-shell").args(["msg", "activity-open", unit]).spawn() {
        Ok(mut child) => {
            tokio::spawn(async move { child.wait().await });
        }
        Err(e) => log::warn!("session: could not open Activity: {e}"),
    }
}

/// A readable name from an app unit: `app-gnome-org.mozilla.firefox-1234.scope` -> `Firefox`.
fn app_name(unit: &str) -> String {
    if let Some(name) = launch_scope_name(unit) {
        return name;
    }
    let base = unit.strip_prefix("app-").unwrap_or(unit);
    let base = base.rsplit_once('.').filter(|(_, ext)| *ext == "scope" || *ext == "service").map_or(base, |(b, _)| b);
    let base = base.split('@').next().unwrap_or(base);
    let base =
        base.rsplit_once('-').filter(|(_, tail)| tail.chars().all(|c| c.is_ascii_hexdigit())).map_or(base, |(b, _)| b);
    // A launcher prefix (`gnome-`, `andromeda-`, `flatpak-`) comes before a reverse-DNS app id.
    let base = base.split_once('-').filter(|(_, id)| id.contains('.')).map_or(base, |(_, id)| id);
    let name = base.rsplit('.').next().unwrap_or(base);
    let mut chars = name.chars();
    chars.next().map_or_else(String::new, |first| first.to_uppercase().chain(chars).collect())
}

/// The compositor's launch scopes (`app-andromeda-<pid>-<n>.scope`, in the user manager's app.slice) hold no app id:
/// they take the name of their oldest process (`zen-bin` -> `Zen`).
fn launch_scope_name(unit: &str) -> Option<String> {
    let (pid, n) = unit.strip_prefix("app-andromeda-")?.strip_suffix(".scope")?.split_once('-')?;
    if pid.is_empty() || n.is_empty() || !pid.chars().chain(n.chars()).all(|c| c.is_ascii_digit()) {
        return None;
    }
    let own = std::fs::read_to_string("/proc/self/cgroup").ok()?;
    let path = own.lines().find_map(|line| line.strip_prefix("0::"))?;
    let start = path.find("/user@")?;
    let manager = &path[..start + path[start..].find(".service")? + ".service".len()];
    let procs = std::fs::read_to_string(format!("/sys/fs/cgroup{manager}/app.slice/{unit}/cgroup.procs")).ok()?;
    let oldest = procs.lines().filter_map(|pid| pid.parse::<u32>().ok()).min()?;
    let comm = std::fs::read_to_string(format!("/proc/{oldest}/comm")).ok()?;
    let comm = comm.trim();
    let comm = comm.strip_suffix("-bin").unwrap_or(comm);
    let mut chars = comm.chars();
    chars.next().map(|first| first.to_uppercase().chain(chars).collect())
}

struct Spec {
    holds: Vec<rules::Hold>,
    alert: Option<Alert>,
}

struct Session {
    engine: Engine,
    log: Log,
    specs: HashMap<String, Spec>,
    /// Open episodes: episode -> (rule id, the system hold ids).
    held: HashMap<u64, (String, Vec<String>)>,
    /// Notification id -> episode.
    alerts: HashMap<u32, u64>,
    /// Open episodes whose alert comes again: episode -> (its start entry, the whole unit the field must fall below).
    again: HashMap<u64, (Entry, f64)>,
    state: Snapshot,
    /// The last Compositor1.Apps sample, for per-app rules.
    apps: Vec<AppRow>,
    /// Open per-app episodes: episode -> the compositor hold ids.
    app_held: HashMap<u64, Vec<String>>,
    /// The last rows of each kind in `KINDS`.
    instances: HashMap<&'static str, Vec<InstanceRow>>,
    /// Wakes the step loop when a new app sample lands.
    wake: Arc<Notify>,
}

type Shared = Arc<Mutex<Session>>;
/// The body of `InterfacesAdded`: interface -> properties.
type Interfaces = HashMap<String, HashMap<String, OwnedVariant>>;

fn variant(value: &toml::Value) -> Option<Variant<'static>> {
    Some(match value {
        toml::Value::String(s) => s.clone().into(),
        toml::Value::Integer(i) => i32::try_from(*i).ok()?.into(),
        toml::Value::Float(f) => (*f).into(),
        toml::Value::Boolean(b) => (*b).into(),
        toml::Value::Array(items) => {
            items.iter().map(|i| i.as_str().map(str::to_owned)).collect::<Option<Vec<_>>>()?.into()
        }
        _ => return None,
    })
}

impl Session {
    async fn place(&self, system: &Connection, rule: &str) -> Vec<String> {
        let mut ids = Vec::new();
        for hold in self.specs.get(rule).map(|s| s.holds.as_slice()).unwrap_or_default() {
            if !SYSTEM_KNOBS.contains(&hold.knob.as_str()) {
                continue;
            }
            let Some(value) = variant(&hold.value) else { continue };
            let reply = system
                .call_method(
                    Some(NAME),
                    knobs::PATH,
                    Some("org.andromeda.System1.Knobs"),
                    "Hold",
                    &(hold.knob.as_str(), value, rule),
                )
                .await;
            match reply.and_then(|r| r.body().deserialize::<String>()) {
                Ok(id) => ids.push(id),
                Err(e) => log::warn!("session: {rule} could not hold {}: {e}", hold.knob),
            }
        }
        ids
    }

    /// Places a per-app episode's holds on its app through Compositor1.Apps; a hold with a `when` only if it holds.
    async fn place_app(&self, session: &Connection, entry: &Entry) -> Vec<String> {
        let mut ids = Vec::new();
        let Some((rule, _)) = self.engine.rules().find(|(r, _)| r.id == entry.rule) else { return ids };
        let Some(app) = self.apps.iter().find(|a| a.0 == entry.instance) else { return ids };
        // Decided before the first call: the values borrow state that must not live across an await.
        let holds: Vec<&rules::Hold> = {
            let values = AppValues { state: &self.state, app };
            let values = RuleValues { state: &values, params: &rule.params };
            rule.holds
                .iter()
                .zip(&rule.hold_when)
                .filter(|(_, when)| when.as_ref().is_none_or(|w| w.holds(&values)))
                .map(|(hold, _)| hold)
                .collect()
        };
        for hold in holds {
            let reply = match (hold.knob.as_str(), hold.value.as_str()) {
                ("app.tier", Some(tier)) => {
                    session
                        .call_method(
                            Some(COMPOSITOR),
                            APPS_PATH,
                            Some(APPS),
                            "HoldTier",
                            &(entry.instance.as_str(), tier, entry.rule.as_str()),
                        )
                        .await
                }
                ("app.freeze", _) => {
                    session
                        .call_method(
                            Some(COMPOSITOR),
                            APPS_PATH,
                            Some(APPS),
                            "HoldFreeze",
                            &(entry.instance.as_str(), entry.rule.as_str()),
                        )
                        .await
                }
                _ => continue,
            };
            match reply.and_then(|r| r.body().deserialize::<String>()) {
                Ok(id) => ids.push(id),
                Err(e) => log::warn!("session: {} could not hold {} on {}: {e}", entry.rule, hold.knob, entry.instance),
            }
        }
        ids
    }

    async fn alert(&mut self, session: &Connection, entry: &Entry) {
        let Some(alert) = self.specs.get(&entry.rule).and_then(|s| s.alert.clone()) else { return };
        let (summary, body) = alert_text(&alert.text);
        let cpu = entry.trigger.iter().find(|(k, _)| k == "app.cpu_pct").and_then(|(_, v)| v.parse::<f64>().ok());
        let (cache, trash) = if alert.text == "storage_low" { cleanup_sizes().await } else { (0, 0) };
        let field = |name: &str| match self.state.value_of(name) {
            Some(Value::Num(n)) => format!("{n:.1}"),
            Some(Value::Str(s)) => s,
            _ => String::new(),
        };
        let fill = |text: &str| {
            let mut text =
                text.replace("{app}", &app_name(&entry.instance)).replace("{name}", &instance_name(&entry.instance));
            for (name, value) in &entry.trigger {
                let shown = value.parse::<f64>().map_or_else(|_| value.clone(), |n| format!("{n:.0}"));
                text = text.replace(&format!("{{{name}}}"), &shown);
            }
            for name in ["startup.boot_s", "startup.boot_median_s", "startup.login_s", "startup.login_median_s"] {
                text = text.replace(&format!("{{{name}}}"), &field(name));
            }
            text.replace("{cpu}", &cpu.map_or_else(String::new, |c| format!("{c:.0}")))
                .replace("{free}", &field("storage.free_gb"))
                .replace("{mount}", &field("storage.mount"))
                .replace("{drive}", &field("storage.drive"))
                .replace("{fsmount}", &field("storage.fs_mount"))
                .replace("{cache}", &human_bytes(cache))
                .replace("{trash}", &human_bytes(trash))
        };
        let (summary, mut body) = (fill(summary), fill(body));
        let per_process = ["wakeups", "background_cpu", "memory_leak"].contains(&alert.text.as_str());
        let pid = entry.instance.rsplit_once(' ').and_then(|(_, pid)| pid.parse::<u32>().ok());
        if per_process && pid.is_some_and(procs::is_desktop) {
            body.push_str(" It is part of the desktop: please report it as a bug.");
        }
        let actions: Vec<&str> = match alert.action.as_deref() {
            Some("undo") => vec!["undo", "Undo"],
            Some("open") => vec!["default", "Open"],
            Some("portal") => vec!["default", "Sign In"],
            _ => Vec::new(),
        };
        // Power alerts keep the battery symbol; health alerts (crashes, services, memory, startup) a warning sign.
        let power = [
            "low_power_plan",
            "battery_critical",
            "drainer",
            "leaving_home",
            "battery_worn",
            "sleep_shallow",
            "wakeups",
            "background_cpu",
        ];
        let icon =
            if power.contains(&alert.text.as_str()) { "battery-caution-symbolic" } else { "dialog-warning-symbolic" };
        let urgency: u8 = match alert.urgency.as_str() {
            "critical" => 2,
            "low" => 0,
            _ => 1,
        };
        // A repeat alert replaces the episode's earlier notification instead of adding one.
        let replaces = self.alerts.iter().find(|(_, e)| **e == entry.episode).map_or(0, |(n, _)| *n);
        let hints = HashMap::from([
            ("urgency", urgency.into()),
            ("x-andromeda-rule", entry.rule.as_str().into()),
            ("x-andromeda-episode", entry.id.as_str().into()),
        ]);
        let notice = notify::Notice {
            app: "Andromeda",
            replaces,
            icon,
            summary: &summary,
            body: &body,
            actions: &actions,
            hints,
        };
        match notify::notify(session, &notice).await {
            Ok(id) => {
                self.alerts.remove(&replaces);
                self.alerts.insert(id, entry.episode);
            }
            Err(e) => log::warn!("session: alert for {}: {e}", entry.rule),
        }
    }

    async fn commit(&mut self, system: &Connection, session: &Connection, changes: Changes) {
        let Changes { entries, apply, .. } = changes;
        for entry in entries {
            if let Err(e) = self.log.append(&entry) {
                log::warn!("explain log: {e}");
            }
            if let Ok(emitter) = SignalEmitter::new(session, explain::PATH) {
                explain::Explain::entry(&emitter, entry.to_dict()).await.logged("emit Explain entry");
            }
            if entry.event == "started" {
                if entry.instance.is_empty() {
                    let ids = self.place(system, &entry.rule).await;
                    self.held.insert(entry.episode, (entry.rule.clone(), ids));
                } else {
                    let ids = self.place_app(session, &entry).await;
                    self.app_held.insert(entry.episode, ids);
                }
                self.alert(session, &entry).await;
                // A captive portal: its sign-in page opens once per episode, the alert reopens it.
                if self.alert_action(Some(&entry.rule)) == Some("portal") {
                    open_portal(system).await;
                }
                let field = self.specs.get(&entry.rule).and_then(|s| s.alert.as_ref()).and_then(|a| a.again.as_deref());
                if let Some(Value::Num(now)) = field.and_then(|f| self.state.value_of(f)) {
                    self.again.insert(entry.episode, (entry, now.floor()));
                }
                continue;
            }
            self.again.remove(&entry.episode);
            for id in self.app_held.remove(&entry.episode).unwrap_or_default() {
                // The hold is gone already when the app or the compositor ended.
                session
                    .call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), "Release", &(id,))
                    .await
                    .expected("release app hold");
            }
            for id in self.held.remove(&entry.episode).map(|(_, ids)| ids).unwrap_or_default() {
                // The hold may already be gone (a user Set ended it, or the system part restarted).
                system
                    .call_method(Some(NAME), knobs::PATH, Some("org.andromeda.System1.Knobs"), "Release", &(id,))
                    .await
                    .expected("release knob hold");
            }
            let ended: Vec<u32> = self.alerts.iter().filter(|(_, e)| **e == entry.episode).map(|(n, _)| *n).collect();
            for note in ended {
                self.alerts.remove(&note);
                notify::close(session, note).await.expected("close alert notification");
            }
        }
        for (knob, value) in apply {
            if SYSTEM_KNOBS.contains(&knob) {
                continue;
            }
            if knob == "qos.freeze_hidden" {
                let on = value == Some(KnobValue::Bool(true));
                if let Err(e) =
                    session.call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), "SetFreezeHidden", &(on,)).await
                {
                    log::warn!("session: {knob}: {e}");
                }
            }
            let method = match knob {
                "display.fps_cap_hidden" => Some("SetHiddenFpsCap"),
                "display.refresh_cap_hz" => Some("SetRefreshCap"),
                _ => None,
            };
            if let Some(method) = method {
                #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)] // Hz from a rule, 0 = no cap
                let hz = match value {
                    Some(KnobValue::Num(n)) => n.max(0.0) as u32,
                    _ => 0,
                };
                if let Err(e) = session.call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), method, &(hz,)).await {
                    log::warn!("session: {knob}: {e}");
                }
            }
            publish(session, knob, value.as_ref()).await;
        }
    }

    /// Steps the rules on the current state, then the per-app rules on the last app sample.
    async fn step_all(&mut self, system: &Connection, session: &Connection) {
        let by_rule = self
            .held
            .values()
            .any(|(rule, _)| self.specs.get(rule).is_some_and(|s| s.holds.iter().any(|h| h.knob == "power.profile")));
        self.state.set_flag(PROFILE_BY_RULE, by_rule);
        self.state.set_clock(now_ms() / 1000);
        let state = self.state.clone();
        let changes = self.engine.step(&state, Instant::now(), now_ms());
        self.commit(system, session, changes).await;
        self.alert_again(session).await;
        let changes = {
            let apps = self.apps.clone();
            let values: Vec<AppValues<'_>> = apps.iter().map(|app| AppValues { state: &state, app }).collect();
            let rows: Vec<(String, &dyn crate::expr::Values)> =
                apps.iter().zip(&values).map(|(a, v)| (a.0.clone(), v as &dyn crate::expr::Values)).collect();
            self.engine.step_instances("app", &rows, Instant::now(), now_ms())
        };
        self.commit(system, session, changes).await;
        for kind in KINDS {
            let changes = {
                let rows = self.instances.get(kind).map(Vec::as_slice).unwrap_or_default();
                let values: Vec<InstanceValues<'_>> =
                    rows.iter().map(|(_, fields)| InstanceValues { state: &state, fields }).collect();
                let rows: Vec<(String, &dyn crate::expr::Values)> =
                    rows.iter().zip(&values).map(|(r, v)| (r.0.clone(), v as &dyn crate::expr::Values)).collect();
                self.engine.step_instances(kind, &rows, Instant::now(), now_ms())
            };
            self.commit(system, session, changes).await;
        }
    }

    /// Sends an open episode's alert again once its `again` field is below the next whole unit.
    async fn alert_again(&mut self, session: &Connection) {
        let due: Vec<(u64, Entry, f64)> = self
            .again
            .iter()
            .filter_map(|(episode, (entry, below))| {
                let field = self.specs.get(&entry.rule)?.alert.as_ref()?.again.as_deref()?;
                let Some(Value::Num(now)) = self.state.value_of(field) else { return None };
                (now < *below).then(|| (*episode, entry.clone(), now.floor()))
            })
            .collect();
        for (episode, entry, below) in due {
            self.alert(session, &entry).await;
            self.again.insert(episode, (entry, below));
        }
    }

    /// The system part is back: places the holds of the open episodes again.
    async fn resume(&mut self, system: &Connection) {
        let open: Vec<(u64, String)> = self.held.iter().map(|(e, (rule, _))| (*e, rule.clone())).collect();
        for (episode, rule) in open {
            let ids = self.place(system, &rule).await;
            self.held.insert(episode, (rule, ids));
        }
    }

    /// A user change ended one of our system holds: that is the Undo of its episode.
    async fn released(&mut self, system: &Connection, session: &Connection, id: &str) {
        let episode = self.held.iter().find(|(_, (_, ids))| ids.iter().any(|i| i == id)).map(|(e, _)| *e);
        if let Some(episode) = episode {
            self.undo(system, session, episode).await;
        }
    }

    /// A notification action: Undo ends the episode; the default action of a per-app alert opens Activity on it.
    async fn action(&mut self, system: &Connection, session: &Connection, note: u32, action: &str) {
        match (self.alerts.get(&note).copied(), action) {
            (Some(episode), "undo") => {
                self.undo(system, session, episode).await;
            }
            (Some(episode), "default") => {
                if let Some((rule, app)) = self.engine.instance_of(episode) {
                    if rule.per.as_deref() == Some("app") {
                        open_activity(app);
                    }
                } else if self.alert_action(self.held.get(&episode).map(|(rule, _)| rule.as_str())) == Some("portal") {
                    open_portal(system).await;
                }
            }
            _ => {}
        }
    }

    fn alert_action(&self, rule: Option<&str>) -> Option<&str> {
        self.specs.get(rule?)?.alert.as_ref()?.action.as_deref()
    }

    async fn undo(&mut self, system: &Connection, session: &Connection, episode: u64) -> bool {
        let Some(changes) = self.engine.undo(episode, now_ms()) else { return false };
        self.commit(system, session, changes).await;
        true
    }
}

/// `/org/andromeda/System1/Knobs` on the session bus: the effective value of each knob the session part owns, for
/// the clients that apply one (the shell for `display.brightness_step`).
#[derive(Default)]
struct SessionKnobs {
    effective: HashMap<String, OwnedVariant>,
}

#[interface(name = "org.andromeda.System1.Knobs")]
impl SessionKnobs {
    /// Knob -> value while a hold sets it; a knob with no hold is absent.
    #[zbus(property)]
    fn effective(&self) -> HashMap<String, OwnedVariant> {
        self.effective.iter().filter_map(|(k, v)| Some((k.clone(), v.try_clone().ok()?))).collect()
    }
}

async fn publish(session: &Connection, knob: &str, value: Option<&KnobValue>) {
    let Ok(iface) = session.object_server().interface::<_, SessionKnobs>(knobs::PATH).await else { return };
    {
        let mut knobs = iface.get_mut().await;
        match value.and_then(|v| OwnedVariant::try_from(Variant::from(v)).ok()) {
            Some(v) => knobs.effective.insert(knob.to_owned(), v),
            None => knobs.effective.remove(knob),
        };
    }
    iface.get().await.effective_changed(iface.signal_emitter()).await.logged("emit effective_changed");
}

/// The session's explain log merged with the system part's.
struct SessionExplain {
    shared: Shared,
    system: Connection,
}

#[interface(name = "org.andromeda.System1.Explain")]
impl SessionExplain {
    async fn list(&self, since_usec: u64) -> Vec<HashMap<String, OwnedVariant>> {
        let system: Vec<HashMap<String, OwnedVariant>> = match self
            .system
            .call_method(Some(NAME), explain::PATH, Some("org.andromeda.System1.Explain"), "List", &(since_usec,))
            .await
        {
            Ok(reply) => reply.body().deserialize().unwrap_or_default(),
            Err(_) => Vec::new(),
        };
        let own = self.shared.lock().await.log.since(since_usec / 1000);
        let mut all: Vec<(u64, HashMap<String, OwnedVariant>)> =
            own.iter().map(|e| (e.time_ms * 1000, e.to_dict())).collect();
        for entry in system {
            let time = entry.get("time_usec").and_then(|v| u64::try_from(v).ok()).unwrap_or(0);
            all.push((time, entry));
        }
        all.sort_by_key(|(time, _)| *time);
        all.into_iter().map(|(_, e)| e).collect()
    }

    /// Undoes a session entry here, or passes a system entry to the system part.
    async fn undo(&self, entry: &str, #[zbus(connection)] session: &Connection) -> zbus::fdo::Result<()> {
        let mut inner = self.shared.lock().await;
        if let Some(episode) = inner.log.since(0).into_iter().find(|e| e.id == entry).map(|e| e.episode) {
            return if inner.undo(&self.system, session, episode).await {
                Ok(())
            } else {
                Err(zbus::fdo::Error::Failed("the episode already ended".into()))
            };
        }
        drop(inner);
        self.system
            .call_method(Some(NAME), explain::PATH, Some("org.andromeda.System1.Explain"), "Undo", &(entry,))
            .await
            .map(|_| ())
            .map_err(|e| zbus::fdo::Error::Failed(e.to_string()))
    }
}

fn rules_dir() -> PathBuf {
    std::env::var_os("ANDROMEDA_RULES_DIR").map_or_else(|| "/usr/share/andromeda/system/rules".into(), PathBuf::from)
}

fn settings_path() -> Option<PathBuf> {
    std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
        .map(|c| c.join("andromeda/system-rules.toml"))
}

/// The rules, their alert specs, and the rules that failed to load with why.
fn load_rules() -> (Engine, HashMap<String, Spec>, Vec<(String, String)>) {
    let mut rules = Vec::new();
    let mut broken = Vec::new();
    let mut paths: Vec<PathBuf> = std::fs::read_dir(rules_dir())
        .map(|dir| dir.filter_map(|e| e.ok().map(|e| e.path())).collect())
        .unwrap_or_default();
    paths.retain(|p| p.extension().is_some_and(|e| e == "toml"));
    paths.sort();
    for path in paths {
        let text = std::fs::read_to_string(&path).unwrap_or_default();
        match rules::load(&text, &Fields) {
            Ok(loaded) => {
                for rule in loaded {
                    match rule {
                        Ok(rule) if rule.scope == Scope::Session => rules.push(rule),
                        Ok(_) => {}
                        Err((id, why)) => {
                            log::warn!("rule {id} is off: {why}");
                            broken.push((id, why));
                        }
                    }
                }
            }
            Err(e) => log::warn!("{}: {e}", path.display()),
        }
    }
    for (id, why) in rules::resolve_modes(&mut rules) {
        log::warn!("rule {id} is off: {why}");
        broken.push((id, why));
    }
    let specs = rules.iter().map(|r| (r.id.clone(), Spec { holds: r.holds.clone(), alert: r.alert.clone() })).collect();
    let knobs = vec![
        Knob::new("power.profile", Merge::LowestPower),
        Knob::new("network.wifi_power_save", Merge::AnyTrue),
        Knob::new("display.brightness_step", Merge::Min),
        Knob::new("display.fps_cap_hidden", Merge::Min),
        Knob::new("display.refresh_cap_hz", Merge::Min),
        Knob::new("qos.freeze_hidden", Merge::AnyTrue),
        Knob::new("notifications.dnd", Merge::AnyTrue),
        Knob::new("battery.charge_limit", Merge::AnyTrue),
    ];
    let (mut engine, refused) = Engine::new(knobs, rules, now_ms());
    for (id, why) in refused {
        log::warn!("rule {id} is off: {why}");
        broken.push((id, why));
    }
    let text = settings_path().and_then(|p| std::fs::read_to_string(p).ok()).unwrap_or_default();
    match rules::parse_settings(&text) {
        Ok(settings) => {
            for (id, setting) in settings {
                if let Err(e) = engine.configure(&id, setting.enabled, &setting.params, now_ms()) {
                    log::warn!("settings: {e}");
                }
            }
        }
        Err(e) => log::warn!("{e}"),
    }
    (engine, specs, broken)
}

/// `/org/andromeda/System1/Rules` on the session bus: the rules as Settings rows.
struct RulesObject {
    shared: Shared,
    system: Connection,
    broken: Vec<(String, String)>,
}

fn param_variant(value: &Value) -> Option<OwnedVariant> {
    let variant: Variant<'_> = match value {
        Value::Num(n) => (*n).into(),
        Value::Bool(b) => (*b).into(),
        Value::Str(s) => s.as_str().into(),
    };
    OwnedVariant::try_from(variant).ok()
}

#[interface(name = "org.andromeda.System1.Rules")]
impl RulesObject {
    /// Each rule: id, on, why it cannot run ("" when it loaded), and its params.
    async fn list(&self) -> Vec<(String, bool, String, HashMap<String, OwnedVariant>)> {
        let inner = self.shared.lock().await;
        let mut out: Vec<_> = inner
            .engine
            .rules()
            .map(|(rule, enabled)| {
                let params = rule.params.iter().filter_map(|(k, v)| Some((k.clone(), param_variant(v)?))).collect();
                (rule.id.clone(), enabled, String::new(), params)
            })
            .collect();
        out.extend(self.broken.iter().map(|(id, why)| (id.clone(), false, why.clone(), HashMap::new())));
        out
    }

    /// Turns a rule on or off and sets its params (numbers as d, switches as b); stored in
    /// ~/.config/andromeda/system-rules.toml.
    async fn set(
        &self,
        id: &str,
        enabled: bool,
        params: HashMap<String, OwnedVariant>,
        #[zbus(connection)] session: &Connection,
    ) -> zbus::fdo::Result<()> {
        let params: Vec<(String, Value)> = params
            .into_iter()
            .map(|(k, v)| {
                let value = f64::try_from(&v).map(Value::Num).or_else(|_| bool::try_from(&v).map(Value::Bool));
                value.map(|value| (k.clone(), value)).map_err(|_| zbus::fdo::Error::InvalidArgs(format!("{k}: d or b")))
            })
            .collect::<zbus::fdo::Result<_>>()?;
        let mut inner = self.shared.lock().await;
        let changes = inner.engine.configure(id, enabled, &params, now_ms()).map_err(zbus::fdo::Error::InvalidArgs)?;
        let (rule, _) =
            inner.engine.rules().find(|(r, _)| r.id == id).ok_or_else(|| zbus::fdo::Error::Failed(id.into()))?;
        let mut entry = toml::Table::new();
        entry.insert("enabled".into(), toml::Value::Boolean(enabled));
        for (k, v) in &rule.params {
            match v {
                Value::Num(n) => entry.insert(k.clone(), toml::Value::Float(*n)),
                Value::Bool(b) => entry.insert(k.clone(), toml::Value::Boolean(*b)),
                Value::Str(_) => None,
            };
        }
        save_setting(id, entry).map_err(|e| zbus::fdo::Error::Failed(format!("{e:#}")))?;
        inner.commit(&self.system, session, changes).await;
        Ok(())
    }
}

fn save_setting(id: &str, entry: toml::Table) -> Result<()> {
    let path = settings_path().context("no XDG_CONFIG_HOME or HOME")?;
    let mut table: toml::Table =
        std::fs::read_to_string(&path).ok().and_then(|t| toml::from_str(&t).ok()).unwrap_or_default();
    table.insert(id.to_owned(), toml::Value::Table(entry));
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    let tmp = path.with_extension("tmp");
    std::fs::write(&tmp, toml::to_string(&table)?)?;
    std::fs::rename(tmp, path)?;
    Ok(())
}

pub async fn run() -> Result<()> {
    let system = Connection::system().await?;
    let (engine, specs, broken) = load_rules();
    let state_dir = std::env::var_os("XDG_STATE_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/state")))
        .context("no XDG_STATE_HOME or HOME")?;
    let shared = Arc::new(Mutex::new(Session {
        engine,
        log: Log::new(state_dir.join("andromeda/system/explain.jsonl")),
        specs,
        held: HashMap::new(),
        alerts: HashMap::new(),
        again: HashMap::new(),
        state: Snapshot::default(),
        apps: Vec::new(),
        app_held: HashMap::new(),
        instances: HashMap::new(),
        wake: Arc::new(Notify::new()),
    }));
    let session = zbus::connection::Builder::session()
        .serve_at(explain::PATH, SessionExplain { shared: shared.clone(), system: system.clone() })
        .serve_at(knobs::PATH, SessionKnobs::default())
        .serve_at(RULES, RulesObject { shared: shared.clone(), system: system.clone(), broken })
        .name(NAME)
        .build()
        .await?;
    tokio::spawn(follow_apps(session.clone(), shared.clone()));
    tokio::spawn(follow_presenting(session.clone(), shared.clone()));
    tokio::spawn(follow_procs(shared.clone()));
    tokio::spawn(follow_units(system.clone(), session.clone(), shared.clone()));
    tokio::spawn(follow_crashes(shared.clone()));
    tokio::spawn(follow_startup(
        system.clone(),
        session.clone(),
        shared.clone(),
        state_dir.join("andromeda/system/startup.jsonl"),
    ));
    let _ = sd_notify::notify(&[sd_notify::NotifyState::Ready]);
    log::info!("serving {NAME} on the session bus");
    loop {
        if let Err(e) = Box::pin(follow(&system, &session, &shared)).await {
            log::warn!("session: {e:#}");
        }
        bus::appeared(&system, NAME).await?;
    }
}

/// The state setters of the optional sources in `follow`, in the order of its `extra` remotes.
const EXTRA_SETTERS: [fn(&mut Snapshot, Option<&bus::Props>); 4] =
    [Snapshot::set_memory, Snapshot::set_thermal, Snapshot::set_storage, Snapshot::set_network];

/// The first property change among optional remotes: its index, and false when its stream ended.
async fn changed_any(remotes: &mut [Option<Remote>; 4]) -> (usize, bool) {
    let [memory, thermal, storage, network] = remotes;
    tokio::select! {
        alive = changed(memory) => (0, alive),
        alive = changed(thermal) => (1, alive),
        alive = changed(storage) => (2, alive),
        alive = changed(network) => (3, alive),
    }
}

/// The next property change of an optional remote; false when its stream ended. Never resolves for `None`.
async fn changed(remote: &mut Option<Remote>) -> bool {
    match remote.as_mut() {
        Some(r) => matches!(r.next().await, Some(Ok(()))),
        None => std::future::pending().await,
    }
}

/// A stream of one signal, from `sender` when given.
async fn signals(conn: &Connection, sender: Option<&str>, interface: &str, member: &str) -> Result<MessageStream> {
    let mut rule = MatchRule::builder().msg_type(zbus::message::Type::Signal).interface(interface).member(member);
    if let Some(sender) = sender {
        rule = rule.sender(sender);
    }
    Ok(MessageStream::for_match_rule(rule.build()?, conn, None).await?)
}

/// One life of the system part: follows its state, steps the rules, and re-places the holds of open episodes.
async fn follow(system: &Connection, session: &Connection, shared: &Shared) -> Result<()> {
    let since_s = crate::policy::now_ms() / 1000;
    let gone = bus::vanished(system, NAME);
    let mut power = Remote::new(system, NAME, power::PATH.to_owned(), "org.andromeda.System1.Power").await?;
    // The system part exports the battery once UPower reports it, which can be after this starts.
    let mut added = signals(system, Some(NAME), "org.freedesktop.DBus.ObjectManager", "InterfacesAdded").await?;
    let mut battery =
        Remote::new(system, NAME, BATTERY.to_owned(), "org.andromeda.System1.Battery").await.logged("Battery proxy");
    let mut extra = [
        Remote::new(system, NAME, memory::PATH.to_owned(), "org.andromeda.System1.Memory").await.logged("Memory proxy"),
        Remote::new(system, NAME, thermal::PATH.to_owned(), "org.andromeda.System1.Thermal")
            .await
            .logged("Thermal proxy"),
        Remote::new(system, NAME, storage::PATH.to_owned(), "org.andromeda.System1.Storage")
            .await
            .logged("Storage proxy"),
        Remote::new(system, NAME, network::PATH.to_owned(), "org.andromeda.System1.Network")
            .await
            .logged("Network proxy"),
    ];
    let mut released = signals(system, Some(NAME), "org.andromeda.System1.Knobs", "Released").await?;
    let mut actions = signals(session, None, notify::NAME, "ActionInvoked").await?;
    let me = system.unique_name().map(ToString::to_string).unwrap_or_default();
    {
        let mut inner = shared.lock().await;
        inner.state.set_power(&power.props, since_s);
        inner.state.set_battery(battery.as_ref().map(|b| &b.props));
        for (remote, set) in extra.iter().zip(EXTRA_SETTERS) {
            set(&mut inner.state, remote.as_ref().map(|r| &r.props));
        }
        inner.resume(system).await;
    }
    tokio::pin!(gone);
    loop {
        shared.lock().await.step_all(system, session).await;
        let (deadline, wake) = {
            let inner = shared.lock().await;
            let clock = inner.state.clock_runs().then(|| Instant::now() + CLOCK_STEP);
            let deadline = [inner.engine.deadline(Instant::now()), clock].into_iter().flatten().min();
            (deadline, inner.wake.clone())
        };
        let sleep = async {
            match deadline {
                Some(at) => tokio::time::sleep_until(at.into()).await,
                None => std::future::pending().await,
            }
        };
        let battery_next = async {
            match battery.as_mut() {
                Some(b) => b.next().await,
                None => std::future::pending().await,
            }
        };
        tokio::select! {
            result = &mut gone => return result,
            change = power.next() => {
                change.context("power stream ended")??;
                shared.lock().await.state.set_power(&power.props, since_s);
            }
            change = battery_next => {
                if !matches!(change, Some(Ok(()))) {
                    battery = None;
                }
                let mut inner = shared.lock().await;
                inner.state.set_battery(battery.as_ref().map(|b| &b.props));
            }
            message = added.next() => {
                let message = message.context("InterfacesAdded stream ended")??;
                let Ok((path, _)) = message.body().deserialize::<(zbus::OwnedObjectPath, Interfaces)>() else { continue };
                if battery.is_none() && path.as_str() == BATTERY {
                    battery = Remote::new(system, NAME, BATTERY.to_owned(), "org.andromeda.System1.Battery").await.logged("Battery proxy");
                    shared.lock().await.state.set_battery(battery.as_ref().map(|b| &b.props));
                }
            }
            message = released.next() => {
                let message = message.context("Released stream ended")??;
                let Ok((id, owner)) = message.body().deserialize::<(String, String)>() else { continue };
                if owner == me {
                    shared.lock().await.released(system, session, &id).await;
                }
            }
            (i, alive) = changed_any(&mut extra) => {
                if !alive {
                    extra[i] = None;
                }
                EXTRA_SETTERS[i](&mut shared.lock().await.state, extra[i].as_ref().map(|r| &r.props));
            }
            message = actions.next() => {
                let message = message.context("ActionInvoked stream ended")??;
                let Ok((note, action)) = message.body().deserialize::<(u32, String)>() else { continue };
                shared.lock().await.action(system, session, note, &action).await;
            }
            () = sleep => {}
            () = wake.notified() => {}
        }
    }
}

/// Feeds `display.presenting` and `session.idle` from `Compositor1.Apps` `Presenting`. Without a compositor it is false and it asks again
/// every 30 s, so a compositor that starts later is followed.
async fn follow_presenting(session: Connection, shared: Shared) {
    let set = async |presenting: bool, idle: bool| {
        let mut inner = shared.lock().await;
        inner.state.set_flag("display.presenting", presenting);
        inner.state.set_flag("session.idle", idle);
        inner.wake.notify_one();
    };
    loop {
        if let Ok(mut remote) = Remote::new(&session, COMPOSITOR, APPS_PATH.to_owned(), APPS).await {
            loop {
                let get = |name| bus::get::<bool>(&remote.props, name).unwrap_or(false);
                set(get("Presenting"), get("Idle")).await;
                if !matches!(remote.next().await, Some(Ok(()))) {
                    break;
                }
            }
        }
        set(false, false).await;
        tokio::time::sleep(Duration::from_secs(30)).await;
    }
}

/// Feeds per-app rules: `Compositor1.Apps` samples (`AppStats` every 30 s), asking `List()` each minute so the
/// compositor keeps sampling. Idle, with no `List()` call, while no per-app rule is on.
async fn follow_apps(session: Connection, shared: Shared) {
    let rule = MatchRule::builder()
        .msg_type(zbus::message::Type::Signal)
        .sender(COMPOSITOR)
        .path(APPS_PATH)
        .interface(APPS)
        .member("AppStats")
        .build();
    let stats = match rule {
        Ok(rule) => MessageStream::for_match_rule(rule, &session, None).await,
        Err(e) => Err(e),
    };
    let mut stats = match stats {
        Ok(stream) => stream,
        Err(e) => {
            log::warn!("session: no AppStats stream: {e}");
            return;
        }
    };
    let mut tick = tokio::time::interval(APPS_EVERY);
    loop {
        let rows: Option<Vec<AppRow>> = tokio::select! {
            _ = tick.tick() => {
                let wanted = shared.lock().await.engine.rules().any(|(r, on)| on && r.per.as_deref() == Some("app"));
                if !wanted {
                    continue;
                }
                match session.call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), "List", &()).await {
                    Ok(reply) => reply.body().deserialize().ok(),
                    // No compositor with the API (a nested or older one): per-app rules see no apps.
                    Err(_) => Some(Vec::new()),
                }
            }
            message = stats.next() => match message {
                Some(Ok(message)) => message.body().deserialize::<(Vec<AppRow>,)>().ok().map(|(rows,)| rows),
                _ => return,
            },
        };
        if let Some(rows) = rows {
            let mut inner = shared.lock().await;
            inner.apps = rows;
            inner.wake.notify_one();
        }
    }
}

/// Whether an enabled rule reads instances of `kind`.
async fn wanted(shared: &Shared, kind: &str) -> bool {
    shared.lock().await.engine.rules().any(|(r, on)| on && r.per.as_deref() == Some(kind))
}

async fn set_rows(shared: &Shared, kind: &'static str, rows: Vec<InstanceRow>) {
    let mut inner = shared.lock().await;
    inner.instances.insert(kind, rows);
    inner.wake.notify_one();
}

/// Feeds `per = "process"` rules from `/proc`, off the event loop: each minute while the session is idle, else each
/// 5 min. A wake rate needs two idle samples in a row, so it spans one idle minute.
async fn follow_procs(shared: Shared) {
    let mut sampler = Some(procs::Sampler::default());
    let mut tick = tokio::time::interval(PROCS_IDLE_EVERY);
    let mut ticks = PROCS_EVERY_TICKS;
    loop {
        tick.tick().await;
        let (idle, visible) = {
            let inner = shared.lock().await;
            let units = inner.apps.iter().filter(|a| a.1).map(|a| a.0.clone()).collect();
            let apps = inner.apps.iter().map(|a| a.0.clone()).collect();
            (inner.state.value_of("session.idle") == Some(Value::Bool(true)), procs::Visible { units, apps })
        };
        ticks += 1;
        let due = idle || ticks >= PROCS_EVERY_TICKS;
        if !due || !wanted(&shared, "process").await {
            continue;
        }
        let Some(mut s) = sampler.take() else { return };
        let Ok((s, rows)) = tokio::task::spawn_blocking(move || {
            let rows = s.sample(idle, &visible, Instant::now());
            (s, rows)
        })
        .await
        else {
            return;
        };
        sampler = Some(s);
        ticks = 0;
        set_rows(&shared, "process", rows).await;
    }
}

/// Feeds `per = "unit"` rules: failed units of the system and the user manager.
async fn follow_units(system: Connection, session: Connection, shared: Shared) {
    // Units first seen failed soon after a compositor crash; they stay its victims until they recover.
    let mut victims = std::collections::HashSet::<String>::new();
    loop {
        if wanted(&shared, "unit").await {
            let mut names = units::failed(&system, false).await.unwrap_or_else(|e| {
                log::warn!("session: system units: {e}");
                Vec::new()
            });
            names.extend(units::failed(&session, true).await.unwrap_or_default());
            victims.retain(|v| names.contains(v));
            let fresh_crash =
                crashes::desktop_crashed_at().is_some_and(|at| at.elapsed() <= UNITS_EVERY + crashes::AFTERMATH);
            let rows = names
                .into_iter()
                .map(|n| {
                    let with_desktop = victims.contains(&n) || (fresh_crash && victims.insert(n.clone()));
                    (n, vec![("unit.failed", Value::Bool(true)), ("unit.with_desktop", Value::Bool(with_desktop))])
                })
                .collect();
            set_rows(&shared, "unit", rows).await;
        }
        tokio::time::sleep(UNITS_EVERY).await;
    }
}

/// Feeds `per = "crash"` rules from `journalctl -f`; a crash counts for 24 h.
async fn follow_crashes(shared: Shared) {
    use tokio::io::AsyncBufReadExt;
    let child = tokio::process::Command::new("journalctl")
        .args(["-f", "-n", "0", "-o", "json", "--output-fields=MESSAGE_ID,COREDUMP_EXE,COREDUMP_COMM"])
        .arg(format!("MESSAGE_ID={}", crashes::COREDUMP_ID))
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null())
        .kill_on_drop(true)
        .spawn();
    let mut child = match child {
        Ok(child) => child,
        Err(e) => {
            log::warn!("session: no crash source: {e}");
            return;
        }
    };
    let Some(stdout) = child.stdout.take() else { return };
    let mut lines = tokio::io::BufReader::new(stdout).lines();
    let mut recent = crashes::Recent::default();
    let mut tick = tokio::time::interval(CRASHES_EVERY);
    loop {
        tokio::select! {
            line = lines.next_line() => {
                let Ok(Some(line)) = line else {
                    log::warn!("session: journalctl ended; crashes are not followed");
                    return;
                };
                let Some(exe) = crashes::exe_of(&line) else { continue };
                recent.add(exe, Instant::now());
            }
            _ = tick.tick() => {}
        }
        #[allow(clippy::cast_precision_loss)] // a crash count
        let rows = recent
            .counts(Instant::now())
            .into_iter()
            .map(|(exe, n, with_desktop)| {
                (exe, vec![("crash.count", Value::Num(n as f64)), ("crash.with_desktop", Value::Bool(with_desktop))])
            })
            .collect();
        set_rows(&shared, "crash", rows).await;
    }
}

/// Sets the `startup.*` fields once per login and adds the login to the history.
async fn follow_startup(system: Connection, session: Connection, shared: Shared, path: PathBuf) {
    let now = match startup::measure(&system, &session).await {
        Ok(now) => now,
        Err(e) => {
            log::warn!("session: no startup times: {e}");
            return;
        }
    };
    let history = match startup::record(&path, &now) {
        Ok(history) => history,
        Err(e) => {
            log::warn!("session: {}: {e}", path.display());
            return;
        }
    };
    let t = startup::times(&history, &now);
    let mut inner = shared.lock().await;
    inner.state.set_num("startup.boot_s", Some(t.boot_s));
    inner.state.set_num("startup.login_s", t.login_s);
    inner.state.set_num("startup.boot_median_s", t.boot_median_s);
    inner.state.set_num("startup.login_median_s", t.login_median_s);
    inner.wake.notify_one();
}
