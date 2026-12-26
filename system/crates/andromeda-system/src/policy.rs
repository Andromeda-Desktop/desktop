//! The system part's policy state (docs/system-health.md §5-§6): the knob table and rule engine, the explain log,
//! and the actuators that apply a knob's effective value to its backend.

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{SystemTime, UNIX_EPOCH};

use anyhow::{Result, anyhow};
use tokio::sync::Mutex;
use zbus::Connection;
use zbus::object_server::SignalEmitter;

use crate::before::Before;
use crate::engine::{Changes, Engine};
use crate::explain::{self, Log};
use crate::holds::{Knob, KnobValue, Merge, Source, UserChoice};
use crate::{battery, bus, power, wifi};
use andromeda_rt::logged::Logged;

pub const PROFILE: &str = "power.profile";
/// On: each battery that has a charge limit stops at its end value.
pub const CHARGE_LIMIT: &str = "battery.charge_limit";
pub const WIFI_POWER_SAVE: &str = "network.wifi_power_save";

pub struct Policy {
    pub engine: Engine,
    pub log: Log,
    /// The user's choices of `Kept` knobs, stored across restarts (TOML: knob name = value).
    choices: PathBuf,
    before: Before,
    /// Our power-profiles-daemon hold.
    ppd_hold: Option<power::ProfileHold>,
}

pub type Shared = Arc<Mutex<Policy>>;

pub fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| u64::try_from(d.as_millis()).unwrap_or(u64::MAX))
}

pub fn new(log: PathBuf, choices: PathBuf, before: PathBuf) -> Shared {
    let knobs = vec![
        Knob::new(PROFILE, Merge::LowestPower),
        Knob::kept(CHARGE_LIMIT, Merge::AnyTrue),
        Knob::new(WIFI_POWER_SAVE, Merge::AnyTrue),
    ];
    let (mut engine, _) = Engine::new(knobs, Vec::new(), now_ms());
    load_choices(&choices, &mut engine);
    let before = Before::load(before);
    if let Some(on) = before.charge_limit() {
        engine.init_baseline(CHARGE_LIMIT, KnobValue::Bool(on));
    }
    let mut policy = Policy { engine, log: Log::new(log), choices, before, ppd_hold: None };
    // No hold is placed yet, so nothing may keep what one of the last run set.
    policy.end_wifi_power_save().logged("restore Wi-Fi power save");
    Arc::new(Mutex::new(policy))
}

/// Restores the stored user choices; an unreadable file or entry is skipped.
pub fn load_choices(path: &Path, engine: &mut Engine) {
    let table = match std::fs::read_to_string(path) {
        Ok(text) => match text.parse::<toml::Table>() {
            Ok(table) => table,
            Err(e) => return log::warn!("{}: {e}", path.display()),
        },
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return,
        Err(e) => return log::warn!("{}: {e}", path.display()),
    };
    for (name, value) in &table {
        let value = engine
            .knob(name)
            .filter(|k| k.choice == UserChoice::Kept)
            .and_then(|k| KnobValue::from_toml(value, k.merge));
        match value {
            Some(value) => _ = engine.set_baseline(name, value, now_ms()),
            None => log::warn!("{}: ignored {name}", path.display()),
        }
    }
}

/// Writes every `Kept` user choice (temp file, then rename).
pub fn save_choices(path: &Path, engine: &Engine) -> std::io::Result<()> {
    let table: toml::Table =
        engine.knobs().filter_map(|k| Some((k.name.to_owned(), k.kept_choice()?.to_toml()))).collect();
    let tmp = path.with_extension("tmp");
    std::fs::write(&tmp, table.to_string())?;
    std::fs::rename(tmp, path)
}

impl Policy {
    /// Stores the `Kept` user choices; a failed write keeps them for this run only.
    pub fn store_choices(&mut self) {
        if let Err(e) = save_choices(&self.choices, &self.engine) {
            log::warn!("{}: {e}", self.choices.display());
        } else if self.engine.knob(CHARGE_LIMIT).is_some_and(|k| k.kept_choice().is_some()) {
            self.before.set_charge_limit(None);
        }
    }

    /// Writes the entries, then applies each moved knob. `user_profile` is set when the user picked a profile: it
    /// becomes `ActiveProfile` first (power-profiles-daemon drops every hold then), and our hold is placed again.
    /// A knob that fails does not stop the others; the first error is returned.
    pub async fn commit(&mut self, conn: &Connection, changes: Changes, user_profile: Option<&str>) -> Result<()> {
        let mut done = Ok(());
        for entry in &changes.entries {
            if let Err(e) = self.log.append(entry) {
                log::warn!("explain log: {e}");
            }
            done = done.and(emit(conn, entry).await);
        }
        if let Some(profile) = user_profile {
            let set = power::set_profile(conn, profile).await;
            if set.is_ok() {
                self.ppd_hold = None;
            }
            done = done.and(set);
        }
        if user_profile.is_some() || changes.apply.iter().any(|(k, _)| *k == PROFILE) {
            done = done.and(self.apply_profile(conn).await);
        }
        if let Some((_, Some(KnobValue::Bool(on)))) = changes.apply.iter().find(|(k, _)| *k == CHARGE_LIMIT) {
            done = done.and(self.apply_charge_limit(conn, *on).await);
        }
        if let Some((_, value)) = changes.apply.iter().find(|(k, _)| *k == WIFI_POWER_SAVE) {
            done = done.and(self.apply_wifi_power_save(value.as_ref()));
        }
        done
    }

    async fn apply_charge_limit(&mut self, conn: &Connection, on: bool) -> Result<()> {
        let knob = self.engine.knob(CHARGE_LIMIT);
        let held = knob.is_some_and(|k| matches!(k.effective().1, Source::Holds(..)));
        if held && let Some(KnobValue::Bool(before)) = knob.and_then(|k| k.baseline.value()) {
            self.before.set_charge_limit(Some(*before));
        }
        battery::set_charge_limit(conn, on).await?;
        if !held {
            self.before.set_charge_limit(None);
        }
        Ok(())
    }

    /// For a battery that came: UPower keeps the limit on its own, so it may still have what a hold of an earlier run
    /// set. The user's stored choice, a hold that runs now, or the value from before the holds replaces it.
    pub async fn restore_charge_limit(&mut self, conn: &Connection) -> Result<()> {
        let Some(knob) = self.engine.knob(CHARGE_LIMIT) else { return Ok(()) };
        match knob.effective().0 {
            Some(KnobValue::Bool(on)) if knob.kept_choice().is_some() || self.before.charge_limit().is_some() => {
                self.apply_charge_limit(conn, on).await
            }
            _ => Ok(()),
        }
    }

    fn apply_wifi_power_save(&mut self, value: Option<&KnobValue>) -> Result<()> {
        if value == Some(&KnobValue::Bool(true)) {
            self.before.keep_wifi_power_save(wifi::power_save()?);
            return wifi::set_power_save(true);
        }
        self.end_wifi_power_save()
    }

    fn end_wifi_power_save(&mut self) -> Result<()> {
        wifi::restore_power_save(self.before.wifi_power_save())?;
        self.before.forget_wifi_power_save();
        Ok(())
    }

    /// power-profiles-daemon started, perhaps again: a new one knows no hold, so ours is placed anew.
    pub async fn profiles_back(&mut self, conn: &Connection) -> Result<()> {
        self.release_profile(conn).await;
        self.apply_profile(conn).await
    }

    async fn release_profile(&mut self, conn: &Connection) {
        if let Some(hold) = self.ppd_hold.take() {
            // It fails for a hold that is over already: the daemon restarted, or another program set `ActiveProfile`.
            power::release_profile(conn, &hold).await.expected("release the power profile hold");
        }
    }

    async fn apply_profile(&mut self, conn: &Connection) -> Result<()> {
        let Some(knob) = self.engine.knob(PROFILE) else { return Ok(()) };
        let (value, source) = knob.effective();
        let wanted = match (value, source) {
            (Some(KnobValue::Str(p)), Source::Holds(..)) if Some(&p) != knob_baseline(knob).as_ref() => Some(p),
            _ => None,
        };
        if self.ppd_hold.as_ref().map(|h| &h.profile) == wanted.as_ref() {
            return Ok(());
        }
        self.release_profile(conn).await;
        let Some(profile) = wanted else { return Ok(()) };
        if profile == "balanced" {
            return Err(anyhow!("power-profiles-daemon cannot hold balanced"));
        }
        match power::hold_profile(conn, profile, "andromeda-system rule").await {
            Ok(hold) => self.ppd_hold = Some(hold),
            Err(e) if bus::has_owner(conn, power::PPD).await? => return Err(e),
            // `profiles_back` places it.
            Err(e) => log::info!("the power profile hold waits for {}: {e:#}", power::PPD),
        }
        Ok(())
    }
}

async fn emit(conn: &Connection, entry: &explain::Entry) -> Result<()> {
    let emitter = SignalEmitter::new(conn, explain::PATH)?;
    Ok(explain::Explain::entry(&emitter, entry.to_dict()).await?)
}

fn knob_baseline(knob: &Knob) -> Option<String> {
    match knob.baseline.value() {
        Some(KnobValue::Str(p)) => Some(p.clone()),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::{load_choices, save_choices};
    use crate::engine::Engine;
    use crate::holds::{Baseline, Knob, KnobValue, Merge};

    #[derive(Clone, Copy, Debug)]
    enum Event {
        User(bool),
        AutoHold,
        Release,
        Restart,
    }

    fn engine(path: &std::path::Path) -> Engine {
        let knobs =
            vec![Knob::kept("battery.charge_limit", Merge::AnyTrue), Knob::new("power.profile", Merge::LowestPower)];
        let mut engine = Engine::new(knobs, Vec::new(), 0).0;
        load_choices(path, &mut engine);
        engine
    }

    /// Every sequence of user choices, automatic holds (as `battery.optimized_charging` places them), releases and
    /// restarts: once the user chose, the charge limit is that choice in every later state; before it, an automatic
    /// hold turns it on. `power.profile` keeps the episode model: its user choice is not stored.
    #[test]
    fn kept_user_choice_beats_automatic_holds_across_restarts() {
        let events = [Event::User(true), Event::User(false), Event::AutoHold, Event::Release, Event::Restart];
        let dir = std::env::temp_dir().join(format!("andromeda-kept-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("knobs.toml");
        let len = 5;
        for n in 0..events.len().pow(len) {
            let _ = std::fs::remove_file(&path);
            let mut e = engine(&path);
            let (mut user, mut seeded) = (None, false);
            let mut held;
            let mut trace = Vec::new();
            let mut code = n;
            for _ in 0..len {
                let event = events[code % events.len()];
                code /= events.len();
                trace.push(event);
                match event {
                    Event::User(on) => {
                        e.set_baseline("battery.charge_limit", KnobValue::Bool(on), 0).unwrap();
                        e.set_baseline("power.profile", KnobValue::Str("performance".into()), 0).unwrap();
                        save_choices(&path, &e).unwrap();
                        (user, held) = (Some(on), false);
                    }
                    Event::AutoHold => {
                        if e.knob("battery.charge_limit").unwrap().baseline == Baseline::Unknown {
                            e.init_baseline("battery.charge_limit", KnobValue::Bool(true));
                            seeded = true;
                        }
                        e.hold("battery.charge_limit", ":1.9", "battery.optimized_charging", &true.into(), 0).unwrap();
                        e.hold("power.profile", ":1.9", "power.low_power_plan", &"power-saver".into(), 0).unwrap();
                        held = true;
                    }
                    Event::Release => {
                        e.release(":1.9", None);
                        held = false;
                    }
                    Event::Restart => {
                        e = engine(&path);
                        (held, seeded) = (false, false);
                    }
                }
                let expected = match (user, held) {
                    (Some(on), _) => Some(KnobValue::Bool(on)),
                    (None, true) => Some(KnobValue::Bool(true)),
                    (None, false) => seeded.then_some(KnobValue::Bool(true)),
                };
                assert_eq!(e.knob("battery.charge_limit").unwrap().effective().0, expected, "{trace:?}");
                let profile = e.knob("power.profile").unwrap();
                if held {
                    assert_eq!(profile.effective().0, Some(KnobValue::Str("power-saver".into())), "{trace:?}");
                }
                if matches!(event, Event::Restart) {
                    assert_eq!(profile.baseline, Baseline::Unknown, "{trace:?}");
                }
            }
        }
        std::fs::remove_dir_all(dir).unwrap();
    }
}
