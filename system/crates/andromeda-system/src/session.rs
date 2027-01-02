//! `andromeda-system --session` (docs/system-health.md §1): runs the session-scope rules for one user. It reads the
//! state from the system part, places each episode's holds there (`Knobs.Hold`), alerts through
//! org.freedesktop.Notifications, and serves the merged explain log on the session bus.

use std::collections::{HashMap, VecDeque};
use std::path::{Path, PathBuf};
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
use crate::health_cards::HealthCards;
use crate::holds::{Knob, KnobValue, Merge};
use crate::policy::now_ms;
use crate::rules::RuleValues;
use crate::rules::{self, Alert, Scope};
use crate::state::{AppRow, AppValues, Fields, InstanceRow, InstanceValues, Snapshot};
use crate::{
    NAME, closed, crashes, guard, health_cards, jobs, knobs, memory, network, nm, power, procs, startup, storage,
    store, thermal, units,
};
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
const CRASHES_READ_WAIT: Duration = Duration::from_secs(10);
/// The memory job guard reads /proc/meminfo each second once RAM or swap passes `guard::WATCH_LINE` (zram fills
/// swap in seconds), each 5 s while RAM is more than 60 % used, else each 15 s.
const GUARD_NEAR_EVERY: Duration = Duration::from_secs(1);
/// Reads are compared over this long: a slow disk brings few files in one second.
const GUARD_READS: Duration = Duration::from_secs(10);
const GUARD_BUSY_EVERY: Duration = Duration::from_secs(5);
const GUARD_CALM_EVERY: Duration = Duration::from_secs(15);
const GUARD_BUSY_LINE: f64 = 0.6;
/// A paused job's notice that the user closed comes back after this, so the job keeps its Resume and Stop.
const GUARD_RESHOW_MS: u64 = 60_000;
/// A compositor slowed by swapping must not hold the guard: past this, its last answer stands.
const GUARD_WINDOWS_WAIT: Duration = Duration::from_millis(200);
/// At shutdown the guard gets this long to resume a paused job and close its notice.
const GUARD_RELEASE_WAIT: Duration = Duration::from_secs(2);
/// The instance kinds the session part feeds besides `app`.
const KINDS: [&str; 3] = ["process", "crash", "unit"];

/// Alert strings until the i18n catalog reaches this process: key -> (summary, body).
fn alert_text(key: &str) -> (&'static str, &'static str) {
    match key {
        "low_power_plan" => {
            ("Low Power Mode is on", "The battery is low. The desktop uses less power until you plug in.")
        }
        "battery_critical" => ("Battery critically low", "Plug in now. The computer will soon shut down."),
        "thermal_hot" => {
            ("The computer is hot", "It runs slower to cool down. Background apps use less power until it cools.")
        }
        "fs_errors" => (
            "The file system on {fsmount} has errors",
            "Back up your files soon. A check at the next start can repair it.",
        ),
        "drive_failing" => ("A disk is failing", "Back up your files now. {drive} reports a hardware fault."),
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
        "sleep_stuck" => (
            "The last sleep got stuck",
            "{sleep.fault_by} still hangs. Save your work and restart soon. The system saved a report.",
        ),
        "sleep_unfinished" => (
            "The last sleep ended without a wake",
            "The computer lost power or was restarted before it woke up. The system saved a report.",
        ),
        "battery_worn" => {
            ("The battery is worn", "It holds {battery.health_pct} % of its design capacity. Consider a replacement.")
        }
        _ => ("The desktop changed a setting", "Open Settings > Battery and Power to see why."),
    }
}

/// The text of a health alert that names more than one program.
fn alert_text_many(key: &str) -> Option<(&'static str, &'static str)> {
    Some(match key {
        "wakeups" => ("Some apps keep the computer awake", "{names} woke the CPU often while it was idle."),
        "background_cpu" => {
            ("Some apps use the CPU in the background", "{names} run without a window and drain the battery.")
        }
        "memory_leak" => {
            ("Some apps use more memory over time", "{names} keep growing. A restart of the app frees it.")
        }
        "crashed" => ("Some apps crashed", "{names} crashed in the last day. The system saved crash reports."),
        "unit_failed" => {
            ("Some services failed", "{names} stopped with an error. The system may not work as expected.")
        }
        _ => return None,
    })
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
    health: HealthCards,
    /// Open episodes whose alert comes again: episode -> (its start entry, the whole unit the field must fall below).
    again: HashMap<u64, (Entry, f64)>,
    state: Snapshot,
    /// The state of the last rule step.
    stepped: Snapshot,
    /// The last Compositor1.Apps sample, for per-app rules.
    apps: Vec<AppRow>,
    /// Open per-app episodes: episode -> the compositor hold ids.
    app_held: HashMap<u64, Vec<String>>,
    /// The last rows of each kind in `KINDS`.
    instances: HashMap<&'static str, Vec<InstanceRow>>,
    /// Wakes the step loop when rows, rules or fields changed outside it.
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
        let pid = entry.instance.rsplit_once(' ').and_then(|(_, pid)| pid.parse::<u32>().ok());
        let health = alert_text_many(&alert.text);
        let name = pid
            .and_then(procs::app_unit)
            .map(|unit| app_name(&unit))
            .filter(|name| !name.is_empty())
            .unwrap_or_else(|| instance_name(&entry.instance));
        let names = if health.is_some() {
            let Some(names) = self.health.start(&entry.rule, entry.episode, &name, now_ms()) else { return };
            names
        } else {
            Vec::new()
        };
        let (summary, body) = health.filter(|_| names.len() > 1).unwrap_or_else(|| alert_text(&alert.text));
        let cpu = entry.trigger.iter().find(|(k, _)| k == "app.cpu_pct").and_then(|(_, v)| v.parse::<f64>().ok());
        let (cache, trash) = if alert.text == "storage_low" { cleanup_sizes().await } else { (0, 0) };
        let field = |name: &str| match self.state.value_of(name) {
            Some(Value::Num(n)) => format!("{n:.1}"),
            Some(Value::Str(s)) => s,
            _ => String::new(),
        };
        let fill = |text: &str| {
            let mut text = text.replace("{app}", &app_name(&entry.instance)).replace("{name}", &name);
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
                .replace("{sleep.fault_by}", &field("sleep.fault_by"))
                .replace("{cache}", &human_bytes(cache))
                .replace("{trash}", &human_bytes(trash))
                .replace("{names}", &health_cards::join(&names))
        };
        let (summary, mut body) = (fill(summary), fill(body));
        let per_process = ["wakeups", "background_cpu", "memory_leak"].contains(&alert.text.as_str());
        if per_process && names.len() == 1 && pid.is_some_and(procs::is_desktop) {
            body.push_str(" It is part of the desktop: please report it as a bug.");
        }
        let actions: Vec<&str> = match alert.action.as_deref() {
            Some("undo") => vec!["undo", "Undo"],
            Some("open") => vec!["default", "Open"],
            Some("portal") => vec!["default", "Sign In"],
            _ => Vec::new(),
        };
        // Power alerts keep the battery symbol; health alerts (crashes, services, memory, startup) a warning sign.
        let power =
            ["low_power_plan", "battery_critical", "battery_worn", "sleep_shallow", "wakeups", "background_cpu"];
        let icon =
            if power.contains(&alert.text.as_str()) { "battery-caution-symbolic" } else { "dialog-warning-symbolic" };
        let urgency: u8 = match alert.urgency.as_str() {
            "critical" => 2,
            "low" => 0,
            _ => 1,
        };
        // A repeat alert replaces the episode's earlier notification instead of adding one.
        let replaces = if health.is_some() {
            self.health.replaces(&entry.rule)
        } else {
            self.alerts.iter().find(|(_, e)| **e == entry.episode).map_or(0, |(n, _)| *n)
        };
        // The shell keeps a critical battery banner up until the user acts.
        let category = match alert.text.as_str() {
            "battery_critical" => "os.battery.low",
            _ if urgency == 0 => "device",
            _ => "device.warning",
        };
        let hints = HashMap::from([
            ("urgency", urgency.into()),
            ("x-andromeda-rule", entry.rule.as_str().into()),
            ("x-andromeda-episode", entry.id.as_str().into()),
            ("category", category.into()),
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
            Ok(id) if health.is_some() => self.health.posted(&entry.rule, id),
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
            let mut ended: Vec<u32> =
                self.alerts.iter().filter(|(_, e)| **e == entry.episode).map(|(n, _)| *n).collect();
            ended.extend(self.health.end(entry.episode));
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

    /// Steps the rules on the current state, then the per-app rules on the last app sample. `due`: rows or rules
    /// changed, or a deadline passed; else only a changed field asks for a step.
    async fn step_all(&mut self, system: &Connection, session: &Connection, due: bool) {
        let by_rule = self
            .held
            .values()
            .any(|(rule, _)| self.specs.get(rule).is_some_and(|s| s.holds.iter().any(|h| h.knob == "power.profile")));
        self.state.set_flag(PROFILE_BY_RULE, by_rule);
        self.state.set_clock(now_ms() / 1000);
        if !due && self.state == self.stepped {
            return;
        }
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
        self.stepped = state;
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
    guard: tokio::sync::mpsc::Sender<GuardUndo>,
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
        let inner = self.shared.lock().await;
        if let Some(found) = inner.log.since(0).into_iter().find(|e| e.id == entry) {
            // The guard logs under the same lock: it must be free before the guard answers.
            drop(inner);
            let (reply, answer) = tokio::sync::oneshot::channel();
            let held = if found.rule == GUARD_RULE {
                self.guard.send((found.episode, reply)).await.is_ok() && answer.await.unwrap_or(false)
            } else {
                self.shared.lock().await.undo(&self.system, session, found.episode).await
            };
            return if held { Ok(()) } else { Err(zbus::fdo::Error::Failed("the episode already ended".into())) };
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
                let starts_on = engine.rules().any(|(rule, _)| rule.id == id && rule.starts_on);
                let enabled = setting.enabled.unwrap_or(starts_on);
                if let Err(e) = engine.restore(&id, enabled, setting.params, now_ms()) {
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
    /// Held over one save of the settings file, so that saves follow each other as the calls do.
    saves: Mutex<()>,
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
        let _turn = self.saves.lock().await;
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
        let id = id.to_owned();
        // It waits for the disk, so it runs off the daemon's thread.
        let save = tokio::task::spawn_blocking(move || {
            settings_path().context("no XDG_CONFIG_HOME or HOME").and_then(|p| save_setting(&p, &id, entry))
        });
        inner.commit(&self.system, session, changes).await;
        inner.wake.notify_one();
        drop(inner);
        let saved = save.await.map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?;
        saved.map_err(|e| zbus::fdo::Error::Failed(format!("not saved: {e:#}")))
    }
}

/// Changes one rule's entry in the settings file and waits until it is on disk. A file that does not read stays as it
/// is, with the other entries.
fn save_setting(path: &Path, id: &str, entry: toml::Table) -> Result<()> {
    let (file, table) = store::StateFile::load(path.to_owned(), |bytes| match store::toml_table(bytes) {
        Ok(table) => store::Parsed::Whole(table),
        // A person writes this file: a typo must not turn all their rules off.
        Err(why) => store::Parsed::Refused(why),
    });
    let mut table = table.unwrap_or_default();
    match table.get_mut(id).and_then(toml::Value::as_table_mut) {
        Some(known) => known.extend(entry),
        None => {
            table.insert(id.to_owned(), toml::Value::Table(entry));
        }
    }
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    let written = file.replace(toml::to_string(&table)?.into_bytes()).wait();
    if !written.map_err(anyhow::Error::msg).with_context(|| path.display().to_string())? {
        anyhow::bail!("{}: it cannot be read", path.display());
    }
    Ok(())
}

pub async fn run(shutdown: andromeda_rt::Shutdown) -> Result<()> {
    let system = Connection::system().await?;
    let (guard_undo, guard_undos) = tokio::sync::mpsc::channel(4);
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
        health: HealthCards::default(),
        again: HashMap::new(),
        state: Snapshot::default(),
        stepped: Snapshot::default(),
        apps: Vec::new(),
        app_held: HashMap::new(),
        instances: HashMap::new(),
        wake: Arc::new(Notify::new()),
    }));
    let session = zbus::connection::Builder::session()
        .serve_at(explain::PATH, SessionExplain { shared: shared.clone(), system: system.clone(), guard: guard_undo })
        .serve_at(knobs::PATH, SessionKnobs::default())
        .serve_at(
            RULES,
            RulesObject { shared: shared.clone(), system: system.clone(), broken, saves: Mutex::default() },
        )
        .name(NAME)
        .build()
        .await?;
    tokio::spawn(follow_apps(session.clone(), shared.clone()));
    tokio::spawn(follow_presenting(session.clone(), shared.clone()));
    tokio::spawn(follow_procs(shared.clone()));
    let (hit, hits) = tokio::sync::mpsc::unbounded_channel();
    let guard = tokio::spawn(follow_guard(session.clone(), shared.clone(), shutdown.clone(), guard_undos, hit.clone()));
    tokio::spawn(follow_units(system.clone(), session.clone(), shared.clone()));
    tokio::spawn(follow_crashes(system.clone(), shared.clone()));
    tokio::spawn(follow_closed(system.clone(), session.clone(), shared.clone(), hit, hits));
    tokio::spawn(follow_startup(
        system.clone(),
        session.clone(),
        shared.clone(),
        state_dir.join("andromeda/system/startup.jsonl"),
    ));
    let _ = sd_notify::notify(&[sd_notify::NotifyState::Ready]);
    log::info!("serving {NAME} on the session bus");
    tokio::select! {
        result = follow_system(&system, &session, &shared) => result,
        () = shutdown.cancelled() => {
            // A frozen job ignores the SIGTERM of a logout until the manager's SIGKILL; the guard resumes it first.
            if tokio::time::timeout(GUARD_RELEASE_WAIT, guard).await.is_err() {
                log::warn!("guard: no release within {GUARD_RELEASE_WAIT:?}");
            }
            Ok(())
        }
    }
}

/// Follows the system part across its restarts.
async fn follow_system(system: &Connection, session: &Connection, shared: &Shared) -> Result<()> {
    loop {
        if let Err(e) = Box::pin(follow(system, session, shared)).await {
            log::warn!("session: {e:#}");
        }
        bus::appeared(system, NAME).await?;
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
    let mut woken = true;
    let mut deadline: Option<Instant> = None;
    loop {
        // A change can win the race against a deadline that passed: past a dwell the engine names no new one.
        let due = std::mem::take(&mut woken) || deadline.is_some_and(|at| at <= Instant::now());
        let wake;
        {
            let mut inner = shared.lock().await;
            inner.step_all(system, session, due).await;
            let clock = inner.state.clock_runs().then(|| Instant::now() + CLOCK_STEP);
            deadline = [inner.engine.deadline(Instant::now()), clock].into_iter().flatten().min();
            wake = inner.wake.clone();
        }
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
            () = wake.notified() => woken = true,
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

/// The job the guard holds paused, as its notice shows it.
#[derive(Clone)]
struct GuardNotice {
    shown: Shown,
    key: guard::UnitKey,
    label: String,
    bytes: u64,
    episode: u64,
}

/// Where a paused job's notice is: a paused job always gets its Resume and Stop back.
#[derive(Clone, Copy, PartialEq)]
enum Shown {
    /// The notification server has not answered yet.
    Sending,
    Up(u32),
    /// Closed by the user, lost with a restarted server, or not shown: shown again at `at`, replacing `replaces`.
    Down {
        at: u64,
        replaces: u32,
    },
}

/// A notice call that has not answered in this long is given up and tried again.
const GUARD_NOTIFY_WAIT: Duration = Duration::from_secs(30);
const GUARD_NOTIFY_RETRY_MS: u64 = 5_000;
/// A compositor answer older than this no longer says which processes are Wayland clients.
const GUARD_WINDOWS_FRESH: Duration = Duration::from_secs(5);

/// Settings' Undo on a running `memory.guard` entry: resume that episode's job; the reply says whether it was held.
type GuardUndo = (u64, tokio::sync::oneshot::Sender<bool>);

const GUARD_RULE: &str = "memory.guard";

/// The compositor's clients; `None` when it does not answer in time (or runs without `Compositor1.Apps`).
async fn compositor_windows(session: &Connection) -> Option<jobs::Windows> {
    let call = session.call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), "Windows", &());
    let reply = match tokio::time::timeout(GUARD_WINDOWS_WAIT, call).await {
        Ok(Ok(reply)) => reply,
        Ok(Err(e)) => {
            log::debug!("guard: compositor Windows(): {e}");
            return None;
        }
        Err(_) => {
            log::debug!("guard: compositor Windows() did not answer in {GUARD_WINDOWS_WAIT:?}");
            return None;
        }
    };
    let (focused, clients): (i32, Vec<i32>) = reply.body().deserialize().ok()?;
    Some(jobs::Windows {
        focused: u32::try_from(focused).unwrap_or(0),
        clients: clients.into_iter().filter_map(|pid| u32::try_from(pid).ok()).collect(),
    })
}

/// The unique bus name that owns the notification service, or empty.
async fn notifier(session: &Connection) -> String {
    let Ok(dbus) = zbus::fdo::DBusProxy::new(session).await else { return String::new() };
    let Ok(name) = zbus::names::BusName::try_from(notify::NAME) else { return String::new() };
    dbus.get_name_owner(name).await.map(|owner| owner.to_string()).unwrap_or_default()
}

/// A stream of one interface's signals (`member` all when `None`), optionally of one name's owner changes.
async fn interface_signals(
    session: &Connection,
    interface: &'static str,
    member: Option<&'static str>,
    arg0: Option<&'static str>,
) -> Result<MessageStream> {
    let mut rule = MatchRule::builder().msg_type(zbus::message::Type::Signal).interface(interface);
    if let Some(member) = member {
        rule = rule.member(member);
    }
    if let Some(arg0) = arg0 {
        rule = rule.arg(0, arg0);
    }
    Ok(MessageStream::for_match_rule(rule.build()?, session, None).await?)
}

async fn guard_log(shared: &Shared, session: &Connection, event: &str, notice: &GuardNotice, note: &str) {
    let time_ms = now_ms();
    let entry = Entry {
        id: format!("{time_ms}-{GUARD_RULE}"),
        time_ms,
        rule: GUARD_RULE.to_owned(),
        episode: notice.episode,
        event: event.to_owned(),
        trigger: Vec::new(),
        holds: Vec::new(),
        changes: Vec::new(),
        measured: Some(human_bytes(notice.bytes)),
        note: note.to_owned(),
        instance: format!("{} {}", notice.label, notice.key.pid),
    };
    guard_append(shared, session, &entry).await;
}

async fn guard_append(shared: &Shared, session: &Connection, entry: &Entry) {
    if let Err(e) = shared.lock().await.log.append(entry) {
        log::warn!("explain log: {e}");
    }
    if let Ok(emitter) = SignalEmitter::new(session, explain::PATH) {
        explain::Explain::entry(&emitter, entry.to_dict()).await.logged("emit Explain entry");
    }
}

async fn guard_notify(session: &Connection, notice: &GuardNotice, replaces: u32, stopped: bool) -> u32 {
    let (summary, body, actions): (String, String, &[&str]) = if stopped {
        (
            format!("{} was stopped", notice.label),
            format!(
                "Memory ran out, so it was stopped to keep your apps and terminals open ({}).",
                human_bytes(notice.bytes)
            ),
            &[],
        )
    } else {
        (
            format!("{} is paused", notice.label),
            format!(
                "Memory is almost full, so it was paused ({}). It continues by itself when enough memory is free. \
                 If memory keeps filling, it is stopped.",
                human_bytes(notice.bytes)
            ),
            &["resume", "Resume", "stop", "Stop"],
        )
    };
    // A paused job rests in the centre island with its buttons until it continues: no banner, and nothing in the list.
    let urgency: u8 = if stopped { 1 } else { 0 };
    let mut hints = HashMap::from([
        ("urgency", urgency.into()),
        ("x-andromeda-rule", GUARD_RULE.into()),
        ("category", if stopped { "device.warning" } else { "device" }.into()),
    ]);
    if !stopped {
        hints.insert("transient", true.into());
        hints.insert("x-andromeda-resident", true.into());
    }
    let n = notify::Notice {
        app: "Andromeda",
        replaces,
        icon: "dialog-warning",
        summary: &summary,
        body: &body,
        actions,
        hints,
    };
    match notify::notify(session, &n).await {
        Ok(id) => id,
        Err(e) => {
            log::warn!("guard: notice: {e}");
            0
        }
    }
}

/// The memory job guard (docs/system-health.md §4.4): before systemd-oomd kills a whole terminal tab
/// or app, the largest job that is not a tab's shell or the focused window is frozen, then killed if memory keeps
/// filling or resumed once memory is calm. One guard per user manager: it holds a lock on `app.slice`. Every way out resumes a paused job.
async fn follow_guard(
    session: Connection,
    shared: Shared,
    shutdown: andromeda_rt::Shutdown,
    mut undo: tokio::sync::mpsc::Receiver<GuardUndo>,
    hit: tokio::sync::mpsc::UnboundedSender<closed::Hit>,
) {
    let Some(slice) = jobs::app_slice() else {
        log::warn!("guard: this process is not under a user manager; no memory job guard");
        return;
    };
    let lock = match std::fs::File::open(&slice) {
        Ok(file) => file,
        Err(e) => {
            log::warn!("guard: {}: {e}", slice.display());
            return;
        }
    };
    let locking = tokio::task::spawn_blocking(move || lock.lock().map(|()| lock));
    let _lock = tokio::select! {
        locked = locking => if let Ok(Ok(lock)) = locked {
            lock
        } else {
            log::warn!("guard: could not lock {}", slice.display());
            return;
        },
        () = shutdown.cancelled() => return,
    };
    guard_close_open_episodes(&shared, &session).await;
    // One stream for both notice signals: a click sends ActionInvoked, then NotificationClosed, in this order.
    let streams = tokio::try_join!(
        interface_signals(&session, notify::NAME, None, None),
        interface_signals(&session, "org.freedesktop.DBus", Some("NameOwnerChanged"), Some(notify::NAME)),
    );
    let (mut notices, mut owners) = match streams {
        Ok(streams) => streams,
        Err(e) => {
            log::warn!("guard: no notification signals: {e:#}");
            return;
        }
    };
    let (notified, mut answers) = tokio::sync::mpsc::unbounded_channel();
    let mut run = GuardRun {
        notifier: notifier(&session).await,
        session,
        shared,
        slice,
        clock: Instant::now(),
        guard: guard::Guard::new(),
        full: guard::Full::default(),
        reads: VecDeque::new(),
        ended: None,
        hit,
        notice: None,
        tidy: true,
        wait: GUARD_NEAR_EVERY,
        windows: None,
        notified,
        calls: Vec::new(),
    };
    'run: loop {
        if !run.tick().await {
            break;
        }
        let next = tokio::time::sleep(run.wait);
        tokio::pin!(next);
        loop {
            tokio::select! {
                () = &mut next => break,
                () = shutdown.cancelled() => break 'run,
                message = notices.next() => {
                    let Some(Ok(message)) = message else {
                        log::warn!("guard: notification signals ended");
                        break 'run;
                    };
                    run.notice_signal(&message).await;
                }
                message = owners.next() => {
                    let Some(Ok(message)) = message else {
                        log::warn!("guard: name owner signals ended");
                        break 'run;
                    };
                    if let Ok((_, _, owner)) = message.body().deserialize::<(String, String, String)>() {
                        run.notifier_changed(owner);
                    }
                }
                Some((episode, id)) = answers.recv() => run.notified(episode, id),
                Some((episode, reply)) = undo.recv() => {
                    let held = run.undo(episode).await;
                    if reply.send(held).is_err() {
                        log::debug!("guard: the undo caller left before its answer");
                    }
                }
            }
        }
    }
    run.release(&mut answers).await;
}

/// A `started` guard entry with no end was left by a guard that did not stop cleanly; the job it paused was resumed
/// by the restart's tidy pass, so its episode ends here and Settings shows no Undo for it.
async fn guard_close_open_episodes(shared: &Shared, session: &Connection) {
    let open: Vec<Entry> = {
        let inner = shared.lock().await;
        let all = inner.log.since(0);
        all.iter()
            .filter(|e| e.rule == GUARD_RULE && e.event == "started")
            .filter(|e| !all.iter().any(|o| o.episode == e.episode && o.event != "started"))
            .cloned()
            .collect()
    };
    for started in open {
        let time_ms = now_ms();
        let entry = Entry {
            id: format!("{time_ms}-{GUARD_RULE}"),
            time_ms,
            event: "cleared".to_owned(),
            note: "resumed".to_owned(),
            ..started
        };
        guard_append(shared, session, &entry).await;
    }
}

struct GuardRun {
    session: Connection,
    shared: Shared,
    slice: PathBuf,
    clock: Instant,
    guard: guard::Guard,
    full: guard::Full,
    /// What the disks had read at each look of the last `GUARD_READS`.
    reads: VecDeque<(Instant, Option<jobs::Reads>)>,
    /// The app that was asked to end when all was full.
    ended: Option<jobs::Ended>,
    hit: tokio::sync::mpsc::UnboundedSender<closed::Hit>,
    notice: Option<GuardNotice>,
    /// A frozen cgroup the guard does not hold may be left (at start, after a stop or a failed resume): the next
    /// pass scans and resumes it.
    tidy: bool,
    wait: Duration,
    /// The compositor's last answer and when it came.
    windows: Option<(Instant, jobs::Windows)>,
    /// The unique name of the notification server: only its Resume and Stop count.
    notifier: String,
    /// Notice calls run beside the loop, so a slow notification server never holds it; each answers its notice's
    /// episode and id here.
    notified: tokio::sync::mpsc::UnboundedSender<(u64, u32)>,
    calls: Vec<tokio::task::JoinHandle<()>>,
}

/// A task dropped without `release` (a panic, the runtime's end) still thaws the job it holds.
impl Drop for GuardRun {
    fn drop(&mut self) {
        if let Some(unit) = self.guard.paused()
            && let Err(e) = jobs::resume(&self.slice, &unit.key.cgroup)
        {
            log::warn!("guard: resume {}: {e}", unit.key.cgroup);
        }
    }
}

impl GuardRun {
    fn ms(&self) -> u64 {
        u64::try_from(self.clock.elapsed().as_millis()).unwrap_or(u64::MAX)
    }

    /// One look at memory; false when it cannot be read.
    async fn tick(&mut self) -> bool {
        let level = self.shared.lock().await.state.value_of("memory.level");
        let critical = matches!(level, Some(Value::Str(level)) if level == "critical");
        let meminfo = tokio::fs::read_to_string("/proc/meminfo").await.unwrap_or_default();
        let slice = self.slice.clone();
        self.reads.retain(|(at, _)| at.elapsed() < GUARD_READS);
        let before = self.reads.front().and_then(|(_, reads)| *reads);
        let info = meminfo.clone();
        let looked = move || jobs::waits(&slice, before, &info);
        let jobs::Waits { stall, reread, packed, reads } =
            tokio::task::spawn_blocking(looked).await.unwrap_or_default();
        self.reads.push_back((Instant::now(), reads));
        let pressure = jobs::pressure(&meminfo, critical, stall);
        let Some(pressure) = pressure.map(|p| guard::Pressure { reread, packed, ..p }) else {
            log::warn!("guard: /proc/meminfo has no MemTotal or MemAvailable");
            return false;
        };
        let near = self.guard.paused().is_some()
            || critical
            || pressure.above(guard::WATCH_LINE)
            || pressure.stall >= guard::STALL_WATCH_LINE;
        let now = self.ms();
        let look = if self.tidy { guard::Look::All } else { self.guard.look(now, pressure) };
        let found = match look {
            guard::Look::Nothing => Vec::new(),
            guard::Look::Paused(cgroup) => self.scan(Some(cgroup)).await,
            guard::Look::All => self.scan(None).await,
        };
        let units: Vec<guard::Unit> = found.iter().map(|j| j.unit.clone()).collect();
        let held = self.guard.paused().is_some();
        let actions = self.guard.tick(now, pressure, &units);
        if actions.is_empty() && held && self.guard.paused().is_none() {
            self.end("exited", false).await;
        }
        // Processes the paused job started before the freeze reached them.
        if let Some(unit) = self.guard.paused()
            && let Some(job) = found.iter().find(|j| j.unit.key == unit.key)
            && let Err(e) = jobs::pause(&self.slice, job)
        {
            log::warn!("guard: pause {}: {e}", job.label);
        }
        let busy = held || !actions.is_empty();
        self.apply(actions, &found).await;
        if self.full.step(now, pressure, busy) {
            self.end_one().await;
        }
        let now = self.ms();
        if let Some(notice) = self.notice.as_mut()
            && let Shown::Down { at, replaces } = notice.shown
            && now >= at
        {
            notice.shown = Shown::Sending;
            let notice = notice.clone();
            self.send(notice, replaces, false);
        }
        // Swap fills only once RAM is full, and zram fills it in seconds: from here each second.
        self.wait = if near || self.tidy || pressure.ram_used >= guard::WATCH_LINE {
            GUARD_NEAR_EVERY
        } else if pressure.ram_used > GUARD_BUSY_LINE {
            GUARD_BUSY_EVERY
        } else {
            GUARD_CALM_EVERY
        };
        true
    }

    /// Everything is full and no job is left to pause: one process of the apps goes. When that was the whole app, the
    /// notice of a closed app says so; a browser shows itself which page it lost.
    async fn end_one(&mut self) {
        let (slice, before) = (self.slice.clone(), self.ended.take());
        let end = move || jobs::end_one(&slice, before.as_ref());
        let Ok(Some(ended)) = tokio::task::spawn_blocking(end).await else {
            log::warn!("guard: memory is full and no process could be ended");
            return;
        };
        log::info!("guard: memory is full: ended {} {} in {}", ended.comm, ended.pid, ended.cgroup);
        if let Some(unit) = closed::unit_in_slice(&ended.cgroup)
            && self.hit.send(closed::Hit { unit: unit.to_owned(), whole: false }).is_err()
        {
            log::debug!("guard: nobody follows closed apps");
        }
        self.ended = Some(ended);
    }

    /// The jobs of `app.slice`, or of its one cgroup `within`; resumes each frozen cgroup the guard does not hold.
    async fn scan(&mut self, within: Option<String>) -> Vec<jobs::Job> {
        if let Some(windows) = compositor_windows(&self.session).await {
            self.windows = Some((Instant::now(), windows));
        }
        let dir = self.slice.clone();
        let windows =
            self.windows.as_ref().filter(|(at, _)| at.elapsed() < GUARD_WINDOWS_FRESH).map(|(_, w)| w.clone());
        let scan = move || jobs::scan(&dir, within.as_deref(), windows.as_ref());
        let Ok((found, frozen)) = tokio::task::spawn_blocking(scan).await else {
            return Vec::new();
        };
        let held = self.guard.paused().map(|u| u.key.cgroup.clone());
        self.tidy = false;
        for cgroup in frozen.iter().filter(|c| held.as_ref() != Some(*c)) {
            if let Err(e) = jobs::resume(&self.slice, cgroup) {
                log::warn!("guard: resume {cgroup}: {e}");
                self.tidy = true;
            }
        }
        found
    }

    async fn apply(&mut self, mut actions: Vec<guard::Action>, found: &[jobs::Job]) {
        while !actions.is_empty() {
            for action in std::mem::take(&mut actions) {
                match action {
                    guard::Action::Pause(unit) => {
                        let Some(job) = found.iter().find(|j| j.unit.key == unit.key) else { continue };
                        if let Err(e) = jobs::pause(&self.slice, job) {
                            log::warn!("guard: pause {}: {e}", job.label);
                            actions.extend(self.guard.user_resume(self.ms(), &unit.key));
                            continue;
                        }
                        log::info!("guard: paused {} ({}) in {}", job.label, human_bytes(unit.bytes), unit.key.cgroup);
                        let notice = GuardNotice {
                            shown: Shown::Sending,
                            key: unit.key,
                            label: job.label.clone(),
                            bytes: unit.bytes,
                            episode: now_ms(),
                        };
                        self.send(notice.clone(), 0, false);
                        guard_log(&self.shared, &self.session, "started", &notice, "").await;
                        self.notice = Some(notice);
                    }
                    guard::Action::Resume(key) => {
                        if let Err(e) = jobs::resume(&self.slice, &key.cgroup) {
                            log::warn!("guard: resume {}: {e}", key.cgroup);
                        }
                        self.end("resumed", false).await;
                    }
                    guard::Action::Stop(key) => {
                        if let Err(e) = jobs::stop(&self.slice, &key.cgroup) {
                            log::warn!("guard: stop {}: {e}", key.cgroup);
                        }
                        self.end("stopped", true).await;
                    }
                }
            }
        }
    }

    /// The paused job's episode ends: its notice closes, or says it was stopped. A later pass removes its cgroup.
    async fn end(&mut self, note: &str, stopped: bool) {
        self.tidy = true;
        let Some(notice) = self.notice.take() else { return };
        log::info!("guard: {note} {} ({})", notice.label, human_bytes(notice.bytes));
        // A notice still being sent is closed when its id comes (`notified`).
        let id = match notice.shown {
            Shown::Up(id) | Shown::Down { replaces: id, .. } => id,
            Shown::Sending => 0,
        };
        if stopped {
            self.send(notice.clone(), id, true);
        } else if id != 0 {
            self.close(id);
        }
        guard_log(&self.shared, &self.session, "cleared", &notice, note).await;
    }

    /// Shows the notice beside the loop; a paused job's notice answers its id to `notified`.
    fn send(&mut self, notice: GuardNotice, replaces: u32, stopped: bool) {
        let session = self.session.clone();
        let notified = self.notified.clone();
        self.calls.retain(|call| !call.is_finished());
        self.calls.push(tokio::spawn(async move {
            let call = guard_notify(&session, &notice, replaces, stopped);
            let id = tokio::time::timeout(GUARD_NOTIFY_WAIT, call).await.unwrap_or(0);
            if !stopped {
                let _ = notified.send((notice.episode, id));
            }
        }));
    }

    fn close(&mut self, id: u32) {
        let session = self.session.clone();
        self.calls.retain(|call| !call.is_finished());
        self.calls.push(tokio::spawn(async move {
            let call = notify::close(&session, id);
            if let Ok(result) = tokio::time::timeout(GUARD_NOTIFY_WAIT, call).await {
                result.logged("close guard notice");
            }
        }));
    }

    /// A notice call answered: the notice is up, or is tried again; one for an episode that ended is closed.
    fn notified(&mut self, episode: u64, id: u32) {
        let at = self.ms() + GUARD_NOTIFY_RETRY_MS;
        match self.notice.as_mut().filter(|n| n.episode == episode && n.shown == Shown::Sending) {
            Some(notice) => notice.shown = if id == 0 { Shown::Down { at, replaces: 0 } } else { Shown::Up(id) },
            None if id != 0 => self.close(id),
            None => {}
        }
    }

    /// The notification server restarted or left: the notice it showed is gone, so it is shown again at once.
    fn notifier_changed(&mut self, owner: String) {
        self.notifier = owner;
        let now = self.ms();
        if let Some(notice) = self.notice.as_mut()
            && let Shown::Up(id) = notice.shown
        {
            notice.shown = Shown::Down { at: now, replaces: id };
        }
    }

    /// Resume or Stop on the paused job's notice.
    async fn answer(&mut self, id: u32, action: &str) {
        let shown = |n: &&GuardNotice| id != 0 && n.shown == Shown::Up(id);
        let Some(key) = self.notice.as_ref().filter(shown).map(|n| n.key.clone()) else { return };
        let actions = match action {
            "resume" => self.guard.user_resume(self.ms(), &key),
            "stop" => self.guard.user_stop(self.ms(), &key),
            _ => return,
        };
        self.apply(actions, &[]).await;
    }

    fn closed(&mut self, id: u32) {
        let at = self.ms() + GUARD_RESHOW_MS;
        if let Some(notice) = self.notice.as_mut().filter(|n| id != 0 && n.shown == Shown::Up(id)) {
            notice.shown = Shown::Down { at, replaces: 0 };
        }
    }

    async fn notice_signal(&mut self, message: &zbus::Message) {
        let header = message.header();
        // Any client may send these signals; only the notification server's are the user's.
        if self.notifier.is_empty()
            || header.sender().map(zbus::names::UniqueName::as_str) != Some(self.notifier.as_str())
        {
            return;
        }
        match header.member().map(zbus::names::MemberName::as_str) {
            Some("ActionInvoked") => {
                if let Ok((id, action)) = message.body().deserialize::<(u32, String)>() {
                    self.answer(id, &action).await;
                }
            }
            Some("NotificationClosed") => {
                if let Ok((id, _reason)) = message.body().deserialize::<(u32, u32)>() {
                    self.closed(id);
                }
            }
            _ => {}
        }
    }

    /// Undo in Settings on the paused job's entry: the same as Resume on its notice.
    async fn undo(&mut self, episode: u64) -> bool {
        let Some(key) = self.notice.as_ref().filter(|n| n.episode == episode).map(|n| n.key.clone()) else {
            return false;
        };
        let actions = self.guard.user_resume(self.ms(), &key);
        let held = !actions.is_empty();
        self.apply(actions, &[]).await;
        held
    }

    /// The guard ends: the job it holds runs again and its notice closes, also one still being sent.
    async fn release(&mut self, answers: &mut tokio::sync::mpsc::UnboundedReceiver<(u64, u32)>) {
        if let Some(key) = self.guard.paused().map(|u| u.key.clone()) {
            let actions = self.guard.user_resume(self.ms(), &key);
            self.apply(actions, &[]).await;
        }
        let calls = std::mem::take(&mut self.calls);
        let pending = tokio::time::timeout(GUARD_RELEASE_WAIT / 2, async {
            for call in calls {
                if let Err(e) = call.await {
                    log::warn!("guard: notice call: {e}");
                }
            }
        });
        if pending.await.is_err() {
            log::warn!("guard: notice calls still running at release");
        }
        while let Ok((_, id)) = answers.try_recv() {
            if id != 0 {
                match tokio::time::timeout(GUARD_RELEASE_WAIT / 4, notify::close(&self.session, id)).await {
                    Ok(Ok(())) => {}
                    Ok(Err(e)) => log::warn!("guard: close notice {id}: {e}"),
                    Err(_) => log::warn!("guard: close notice {id} timed out"),
                }
            }
        }
    }
}

const CLOSED_RULE: &str = "memory.closed";
/// Apps closed within this time of the last one join its notice.
const CLOSED_TOGETHER: Duration = Duration::from_secs(60);
/// One kill often follows another, and the compositor needs a moment to see the windows go.
const CLOSED_SETTLE: Duration = Duration::from_secs(2);
/// A large process takes a while to go when memory is short: what still ran is looked at once more after this.
const CLOSED_AGAIN: Duration = Duration::from_secs(4);
/// Notices whose button still opens its apps.
const CLOSED_KEPT: usize = 16;
const REOPEN: &str = "reopen";

struct ClosedNotice {
    id: u32,
    at: Instant,
    apps: Vec<closed::App>,
}

/// What is left of the app in `unit`; `None` when the compositor does not answer.
async fn compositor_app(session: &Connection, unit: &str) -> Option<closed::Left> {
    let body = (unit,);
    let call = session.call_method(Some(COMPOSITOR), APPS_PATH, Some(APPS), "App", &body);
    // Not GUARD_WINDOWS_WAIT: nothing waits for this answer, and the compositor may be slow right now.
    let Ok(reply) = tokio::time::timeout(Duration::from_secs(10), call).await else {
        log::warn!("closed: the compositor did not say which app {unit} is");
        return None;
    };
    let reply = reply.logged("Compositor1.Apps.App")?;
    let (app_id, runs, windows, windowless_ms) = reply.body().deserialize().ok()?;
    Some(closed::Left { app_id, runs, windows, windowless_ms })
}

/// The app ids of the hit units whose app is gone.
async fn closed_apps(session: &Connection, mut hits: Vec<closed::Hit>) -> Vec<String> {
    let mut gone: Vec<String> = Vec::new();
    for again in [false, true] {
        if again {
            tokio::time::sleep(CLOSED_AGAIN).await;
        }
        let mut left = Vec::new();
        for hit in hits {
            match compositor_app(session, &hit.unit).await {
                Some(app) if app.closed() => {
                    // A browser can run in two units.
                    if !gone.iter().any(|id| id.eq_ignore_ascii_case(&app.app_id)) {
                        gone.push(app.app_id);
                    }
                }
                Some(app) if app.app_id.is_empty() => {}
                Some(_) => left.push(hit),
                None => log::info!("closed: {} ran out of memory (whole unit: {})", hit.unit, hit.whole),
            }
        }
        hits = left;
        if hits.is_empty() {
            break;
        }
    }
    gone
}

/// Says which app was closed when memory ran out, and opens it again on a click. A browser
/// that lost one page, a job in a terminal and a job the memory guard stopped are not its business: they say so
/// themselves.
async fn follow_closed(
    system: Connection,
    session: Connection,
    shared: Shared,
    hit: tokio::sync::mpsc::UnboundedSender<closed::Hit>,
    mut hits: tokio::sync::mpsc::UnboundedReceiver<closed::Hit>,
) {
    let slice = jobs::app_slice();
    if slice.is_none() {
        log::info!("closed: this process is not under a user manager; only apps that systemd-oomd ends are named");
    }
    closed::watch(system, slice, hit);
    let Some(mut notices) =
        interface_signals(&session, notify::NAME, None, None).await.logged("closed: notification signals")
    else {
        return;
    };
    // Oldest first. A notice whose banner has gone waits in the notification center, and its button still counts.
    let mut shown: Vec<ClosedNotice> = Vec::new();
    loop {
        tokio::select! {
            hit = hits.recv() => {
                let Some(hit) = hit else { return };
                tokio::time::sleep(CLOSED_SETTLE).await;
                let mut units = vec![hit];
                while let Ok(hit) = hits.try_recv() {
                    if !units.iter().any(|h| h.unit == hit.unit) {
                        units.push(hit);
                    }
                }
                let ids = closed_apps(&session, units).await;
                if !ids.is_empty() {
                    let last = shown.pop_if(|n| n.at.elapsed() < CLOSED_TOGETHER);
                    shown.extend(say_closed(&session, &shared, ids, last).await);
                    let old = shown.len().saturating_sub(CLOSED_KEPT);
                    shown.drain(..old);
                }
            }
            message = notices.next() => {
                let Some(Ok(message)) = message else { return };
                let member = message.header().member().map(ToString::to_string);
                match member.as_deref() {
                    Some("ActionInvoked") => {
                        let Ok((id, action)) = message.body().deserialize::<(u32, String)>() else { continue };
                        if action == REOPEN && let Some(at) = shown.iter().position(|n| n.id == id) {
                            shown.remove(at).apps.iter().for_each(open_again);
                        }
                    }
                    Some("NotificationClosed") => {
                        let Ok((id, _reason)) = message.body().deserialize::<(u32, u32)>() else { continue };
                        shown.retain(|n| n.id != id);
                    }
                    _ => {}
                }
            }
        }
    }
}

fn open_again(app: &closed::App) {
    if app.entry.is_empty() {
        return;
    }
    match tokio::process::Command::new("andromeda-shell").args(["msg", "app-launch", &app.entry]).spawn() {
        Ok(mut child) => {
            tokio::spawn(async move { child.wait().await });
        }
        Err(e) => log::warn!("closed: could not open {}: {e}", app.entry),
    }
}

/// Shows one notice for the closed apps, together with those of `last`, the notice of a moment ago.
async fn say_closed(
    session: &Connection,
    shared: &Shared,
    ids: Vec<String>,
    last: Option<ClosedNotice>,
) -> Option<ClosedNotice> {
    let locale = ["LC_ALL", "LC_MESSAGES", "LANG"].iter().find_map(|v| std::env::var(v).ok().filter(|v| !v.is_empty()));
    let found = tokio::task::spawn_blocking(move || {
        let (dirs, languages) = (closed::entry_dirs(), closed::languages(&locale.unwrap_or_default()));
        ids.iter().map(|id| closed::app(id, &dirs, &languages)).collect::<Vec<_>>()
    });
    let new = found.await.logged("closed: desktop entries")?;
    for app in &new {
        let time_ms = now_ms();
        let entry = Entry {
            id: format!("{time_ms}-{CLOSED_RULE}"),
            time_ms,
            rule: CLOSED_RULE.to_owned(),
            episode: 0,
            event: "cleared".to_owned(),
            trigger: Vec::new(),
            holds: Vec::new(),
            changes: Vec::new(),
            measured: None,
            note: "closed".to_owned(),
            instance: app.name.clone(),
        };
        guard_append(shared, session, &entry).await;
    }
    let (replaces, mut apps) = last.map_or((0, Vec::new()), |n| (n.id, n.apps));
    for app in new {
        if !apps.contains(&app) {
            apps.push(app);
        }
    }
    let summary = closed::notice(&apps);
    let can_open = apps.iter().any(|a| !a.entry.is_empty());
    let mut hints = HashMap::from([
        ("urgency", 1u8.into()),
        ("x-andromeda-rule", CLOSED_RULE.into()),
        ("category", "device.warning".into()),
    ]);
    let mut icon = "dialog-warning";
    if let [app] = apps.as_slice()
        && !app.entry.is_empty()
    {
        hints.insert("desktop-entry", app.entry.as_str().into());
        if !app.icon.is_empty() {
            icon = &app.icon;
        }
    }
    let notice = notify::Notice {
        app: "Andromeda",
        replaces,
        icon,
        summary: &summary,
        body: "The computer ran out of memory.",
        actions: if can_open { &[REOPEN, "Open Again"] } else { &[] },
        hints,
    };
    let id = notify::notify(session, &notice).await.logged("closed: notice")?;
    Some(ClosedNotice { id, at: Instant::now(), apps })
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

fn coredump_removed(msg: &zbus::Message) -> bool {
    if msg.header().path().is_none_or(|p| p.as_str() != units::MANAGER_PATH) {
        return false;
    }
    msg.body().deserialize::<(String, zbus::OwnedObjectPath)>().is_ok_and(|(unit, _)| crashes::is_coredump_unit(&unit))
}

async fn read_crashes(cursor: Option<&str>, started_at: u64) -> Option<String> {
    let mut cmd = tokio::process::Command::new("journalctl");
    cmd.args(["--no-pager", "-q", "-o", "json", "--output-fields=MESSAGE_ID,COREDUMP_EXE,COREDUMP_COMM,COREDUMP_CODE"]);
    if let Some(c) = cursor {
        cmd.arg(format!("--after-cursor={c}"));
    } else {
        cmd.arg(format!("--since=@{started_at}"));
    }
    cmd.arg(format!("MESSAGE_ID={}", crashes::COREDUMP_ID)).kill_on_drop(true);
    match tokio::time::timeout(CRASHES_READ_WAIT, cmd.output()).await {
        Ok(Ok(out)) if out.status.success() => Some(String::from_utf8_lossy(&out.stdout).into_owned()),
        Ok(Ok(out)) => {
            log::warn!("session: crash read failed ({}): {}", out.status, String::from_utf8_lossy(&out.stderr).trim());
            None
        }
        Ok(Err(e)) => {
            log::warn!("session: no crash source: {e}");
            None
        }
        Err(_) => {
            log::warn!("session: crash read timed out after {CRASHES_READ_WAIT:?}");
            None
        }
    }
}

async fn publish_crashes(shared: &Shared, recent: &mut crashes::Recent) {
    #[allow(clippy::cast_precision_loss)] // a crash count
    let rows = recent
        .counts(Instant::now())
        .into_iter()
        .map(|(exe, n, with_desktop)| {
            (exe, vec![("crash.count", Value::Num(n as f64)), ("crash.with_desktop", Value::Bool(with_desktop))])
        })
        .collect();
    set_rows(shared, "crash", rows).await;
}

/// Feeds `per = "crash"` rules via systemd `UnitRemoved` and short `journalctl` reads; a crash counts for 24 h.
async fn follow_crashes(system: Connection, shared: Shared) {
    let started_at = andromeda_rt::crash::now_secs();
    let stream = match signals(&system, Some(units::SYSTEMD), units::MANAGER, "UnitRemoved").await {
        Ok(stream) => stream,
        Err(e) => {
            log::warn!("session: no crash source: {e:#}");
            return;
        }
    };
    // Drain so zbus never stalls on this stream while `journalctl` runs.
    let mut removed = bus::drain(stream);
    if let Err(e) = units::subscribe(&system).await {
        log::warn!("session: no crash source: {e}");
        return;
    }
    let mut cursor: Option<String> = None;
    let mut recent = crashes::Recent::default();
    let mut tick = tokio::time::interval(CRASHES_EVERY);
    let mut pending = true;
    loop {
        if pending {
            pending = false;
            if let Some(output) = read_crashes(cursor.as_deref(), started_at).await {
                let (exes, last_cursor) = crashes::parse_output(&output);
                if let Some(c) = last_cursor {
                    cursor = Some(c);
                }
                if !exes.is_empty() {
                    let now = Instant::now();
                    for exe in exes {
                        recent.add(exe, now);
                    }
                    publish_crashes(&shared, &mut recent).await;
                }
            }
            loop {
                match removed.try_recv() {
                    Ok(Ok(msg)) => {
                        if coredump_removed(&msg) {
                            pending = true;
                        }
                    }
                    Ok(Err(e)) => {
                        log::warn!("session: UnitRemoved stream: {e}; crashes are not followed");
                        return;
                    }
                    Err(tokio::sync::mpsc::error::TryRecvError::Empty) => break,
                    Err(tokio::sync::mpsc::error::TryRecvError::Disconnected) => {
                        log::warn!("session: UnitRemoved stream ended; crashes are not followed");
                        return;
                    }
                }
            }
            continue;
        }
        tokio::select! {
            msg = removed.recv() => {
                let msg = match msg {
                    Some(Ok(msg)) => msg,
                    Some(Err(e)) => {
                        log::warn!("session: UnitRemoved stream: {e}; crashes are not followed");
                        return;
                    }
                    None => {
                        log::warn!("session: UnitRemoved stream ended; crashes are not followed");
                        return;
                    }
                };
                if coredump_removed(&msg) {
                    pending = true;
                }
            }
            _ = tick.tick() => publish_crashes(&shared, &mut recent).await,
        }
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

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn a_settings_file_that_does_not_read_is_not_replaced() {
        let dir = std::env::temp_dir().join(format!("andromeda-rule-settings-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let path = dir.join("system-rules.toml");
        let off = || toml::Table::from_iter([("enabled".to_owned(), false.into())]);
        let both = "[\"a.rule\"]\nenabled = false\n\n[\"b.rule\"]\nenabled = false\n";
        save_setting(&path, "a.rule", off()).unwrap();
        save_setting(&path, "b.rule", off()).unwrap();
        assert_eq!(std::fs::read_to_string(&path).unwrap(), both);

        let broken = format!("{both}[c.rule\n");
        std::fs::write(&path, &broken).unwrap();
        save_setting(&path, "a.rule", off()).unwrap_err();
        assert_eq!(std::fs::read_to_string(&path).unwrap(), broken);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_saved_setting_keeps_a_newer_versions_keys_of_the_rule() {
        let dir = std::env::temp_dir().join(format!("andromeda-rule-newer-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("system-rules.toml");
        std::fs::write(&path, "[\"a.rule\"]\nenabled = true\nquiet = \"newer\"\n").unwrap();
        save_setting(&path, "a.rule", toml::Table::from_iter([("enabled".to_owned(), false.into())])).unwrap();
        assert_eq!(std::fs::read_to_string(&path).unwrap(), "[\"a.rule\"]\nenabled = false\nquiet = \"newer\"\n");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_setting_that_cannot_be_written_is_an_error() {
        use std::os::unix::fs::PermissionsExt;

        let dir = std::env::temp_dir().join(format!("andromeda-rule-unwritable-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("system-rules.toml");
        let text = "[\"a.rule\"]\nenabled = true\n";
        std::fs::write(&path, text).unwrap();
        let mode = |mode| std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(mode)).unwrap();
        mode(0o500);
        // Root writes into it all the same.
        if std::fs::write(dir.join("probe"), "").is_err() {
            let off = toml::Table::from_iter([("enabled".to_owned(), false.into())]);
            save_setting(&path, "a.rule", off).unwrap_err();
            assert_eq!(std::fs::read_to_string(&path).unwrap(), text);
        }
        mode(0o700);
        std::fs::remove_dir_all(dir).unwrap();
    }
}
